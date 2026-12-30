#include "MicrosoftGraph.h"
#include <QDateTime>
#include <algorithm>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QUrlQuery>

namespace MyChatty::MicrosoftGraph {
namespace {
const QString Profile = "get_me";
const QString Mail = "outlook_email_search";

struct Tool {
    QString name;
    QString scope;
    QString description;
    QString fields; // A trailing ? denotes an optional argument.
    bool write = false;
};

const QList<Tool> &definitions()
{
    static const QList<Tool> all{
        {Profile,"User.Read","Get your Microsoft profile.",{}},
        {Mail,"Mail.Read","Search Outlook (from: and other Outlook keywords supported). Defaults to the latest messages. Oldest first is only available without a query.",
            "query? folderName? folderId? order? limit? mailbox?"},
        {"outlook_list_folders","Mail.Read","List mail folders, optionally under a parent.","folderId? mailbox? limit?"},
        {"outlook_read_message","Mail.Read","Read body and recipients, or set headersOnly to get Internet message headers (Received, Authentication-Results, etc.) without the body.","messageId mailbox? headersOnly?"},
        {"outlook_read_thread","Mail.Read","Read messages in an Outlook conversation.","conversationId mailbox? limit?"},
        {"outlook_list_attachments","Mail.Read","List attachment IDs, names, types and sizes.","messageId mailbox? limit?"},
        {"outlook_read_attachment","Mail.Read","Extract the text or image from one file attachment (up to 8 MiB).","messageId attachmentId mailbox?"},
        {"outlook_calendar_search","Calendars.Read","List calendar occurrences in a UTC range. Optionally filter by subject.","start end query? mailbox? limit?"},
        {"outlook_read_event","Calendars.Read","Read a calendar event.","eventId mailbox?"},
        {"find_meeting_availability","Calendars.Read","Get free/busy schedules in 30-minute slots for the specified addresses.","start end attendees"},
        {"sharepoint_find_site","Sites.Read.All","Find SharePoint sites by keyword.","query limit?"},
        {"sharepoint_list_drives","Sites.Read.All","List document libraries at a site. Omit siteId for your OneDrive drives.","siteId? limit?"},
        {"sharepoint_search","Files.Read.All","Search OneDrive and accessible SharePoint documents via Microsoft Search.","query limit?"},
        {"sharepoint_folder_search","Files.Read.All","Browse a drive folder. Omit driveId for OneDrive and itemId for root.","driveId? itemId? limit?"},
        {"sharepoint_read_file","Files.Read.All","Extract file text or an image. Omit driveId for your OneDrive.","driveId? itemId"},
        {"teams_list_chats","Chat.Read","List Teams chats and their members.","limit?"},
        {"teams_list_messages","Chat.Read","Read recent messages in a Teams chat.","chatId limit?"},
        {"chat_message_search","Chat.Read","Search messages in your Teams chats.","query limit?"},
        {"teams_get_meeting","OnlineMeetings.Read","Read meeting information by meeting ID or join URL.","meetingId? joinUrl?"},
        {"outlook_create_draft","Mail.ReadWrite","Create an unsent plain-text Outlook draft.","to subject body",true},
        {"outlook_update_draft","Mail.ReadWrite","Replace recipients, subject and body of an unsent draft.","messageId to subject body",true},
        {"outlook_send_mail","Mail.Send","Send a plain-text message now and save a sent copy.","to subject body",true},
        {"outlook_send_draft","Mail.Send","Send an existing draft only if the expected recipients, subject and text still match. No CC, BCC or attachments.","messageId to subject body",true},
        {"outlook_create_reply_draft","Mail.ReadWrite","Create an unsent reply draft to a message.","messageId body",true},
        {"outlook_create_reply_all_draft","Mail.ReadWrite","Create an unsent reply-all draft.","messageId body",true},
        {"outlook_forward_mail","Mail.Send","Forward a message and its attachments to these recipients.","messageId to body",true},
        {"outlook_modify_labels","Mail.ReadWrite","Replace a message's Outlook categories. An empty list clears them.","messageId categories",true},
        {"outlook_mark_read","Mail.ReadWrite","Mark a message as read or unread.","messageId isRead",true},
        {"outlook_delete_draft","Mail.ReadWrite","Delete an unsent draft.","messageId",true},
        {"outlook_create_event","Calendars.ReadWrite","Create a UTC calendar event. Specified attendees receive invitations.","subject start end body? attendees? location?",true},
        {"outlook_update_event","Calendars.ReadWrite","Update an event. Attendees may receive updates. Supplying attendees replaces the list.","eventId subject? start? end? body? attendees? location?",true},
        {"outlook_delete_event","Calendars.ReadWrite","Delete the event. Attendees may receive cancellations.","eventId",true},
        {"outlook_respond_to_event","Calendars.ReadWrite","Respond to a calendar invitation and notify the organizer.","eventId response body?",true}
    };
    return all;
}

const Tool *definition(const QString &name)
{
    for (const auto &t : definitions())
        if (t.name == name) return &t;
    return nullptr;
}

bool addressList(const QString &key) { return key == "attendees" || key == "to"; }
bool idField(const QString &key) { return key.endsWith("Id") || key == "mailbox"; }

QJsonObject field(const QString &key)
{
    if (key == "limit") return {{"type","integer"},{"minimum",1},{"maximum",10}};
    if (key == "isRead" || key == "headersOnly") return {{"type","boolean"}};
    if (addressList(key) || key == "categories")
        return {{"type","array"},{"minItems",addressList(key) ? 1 : 0},{"maxItems",20},
                {"items",QJsonObject{{"type","string"},{"maxLength",254}}},
                {"description",addressList(key) ? "Email addresses only." : "Category names."}};
    int length = key == "body" ? 32000 : idField(key) || key == "joinUrl" ? 2048 : 256;
    QJsonObject prop{{"type","string"},{"maxLength",length}};
    if (key == "order") prop["enum"] = QJsonArray{"newest","oldest"};
    if (key == "response") prop["enum"] = QJsonArray{"accept","tentativelyAccept","decline"};
    if (key == "folderName") prop["enum"] = QJsonArray{"all","inbox","sentitems","drafts","deleteditems","archive"};
    if (key == "start" || key == "end") prop["description"] = "UTC timestamp, e.g. 2026-03-10T09:00:00Z";
    if (key == "mailbox") prop["description"] = "Shared mailbox or calendar owner's email. Omit for your own.";
    return prop;
}

QJsonObject schema(const Tool &t, bool shared)
{
    QJsonObject properties;
    QJsonArray required;
    for (auto k : t.fields.split(' ',Qt::SkipEmptyParts)) {
        if (k.endsWith('?')) k.chop(1);
        else required.append(k);
        if (k != "mailbox" || shared) properties[k] = field(k);
    }
    return {{"type","object"},{"properties",properties},{"required",required},{"additionalProperties",false}};
}

bool address(const QString &value)
{
    static const QRegularExpression mail(R"(^[^\s@,;<>]+@[^\s@,;<>]+$)");
    return mail.match(value).hasMatch();
}

bool valid(const Tool &t, const QJsonObject &args)
{
    const auto spec = schema(t,true);
    const auto props = spec["properties"].toObject();
    for (auto required : spec["required"].toArray())
        if (!args.contains(required.toString())) return false;
    for (auto i = args.begin(); i != args.end(); ++i) {
        const auto key = i.key();
        const auto value = i.value();
        const auto p = props[key].toObject();
        if (p.isEmpty()) return false;
        if (key == "limit") {
            if (value.toInt() < 1 || value.toInt() > 10) return false;
        } else if (key == "isRead" || key == "headersOnly") {
            if (!value.isBool()) return false;
        } else if (addressList(key) || key == "categories") {
            const auto items = value.toArray();
            if (!value.isArray() || items.size() > 20 || (addressList(key) && items.isEmpty())) return false;
            for (auto item : items) {
                const auto s = item.toString();
                if (s.trimmed().isEmpty() || s.size() > 254 || s.contains(QChar::Null)
                    || (addressList(key) && !address(s))) return false;
            }
        } else {
            const auto s = value.toString();
            if (!value.isString() || s.size() > p["maxLength"].toInt() || s.contains(QChar::Null)
                || (s.trimmed().isEmpty() && key != "body" && key != "location")) return false;
            if (p.contains("enum") && !p["enum"].toArray().contains(key == "folderName" ? s.toLower() : s))
                return false;
            if (idField(key) && !s.contains(QRegularExpression("^[a-zA-Z0-9_!@.,:+~=-]+$"))) return false;
            if (s == "." || s == "..") return false;
            if (key == "mailbox" && !address(s)) return false;
        }
    }
    if (args.contains("start") || args.contains("end")) {
        const auto start = args["start"].toString(), end = args["end"].toString();
        const auto a = QDateTime::fromString(start,Qt::ISODate), b = QDateTime::fromString(end,Qt::ISODate);
        if (!a.isValid() || !b.isValid() || !start.endsWith('Z') || !end.endsWith('Z') || a >= b) return false;
    }
    if (args.contains("folderId") && args.contains("folderName")) return false;
    if (t.name == "teams_get_meeting" && args.contains("joinUrl") == args.contains("meetingId")) return false;
    return t.name != "outlook_update_event" || args.size() > 1;
}

QJsonArray recipients(const QJsonArray &addresses, bool attendees = false)
{
    QJsonArray result;
    for (auto v : addresses) {
        QJsonObject person{{"emailAddress",QJsonObject{{"address",v}}}};
        if (attendees) person["type"] = "required";
        result.append(person);
    }
    return result;
}

QString escaped(QString value) { return value.replace("'","''"); }
}

QString description(const QString &name)
{
    const auto *t = definition(name);
    return t ? t->description : QString{};
}

bool isTool(const QString &name) { return definition(name) != nullptr; }
bool writes(const QString &name)
{
    const auto *t = definition(name);
    return t && t->write;
}

QStringList scopes(const QJsonObject &registration)
{
    QStringList out{"User.Read","offline_access"};
    auto scope = registration["scope"].toString().simplified();
    if (scope.isEmpty())
        scope = registration.isEmpty() ? "Mail.Read"
            : "Mail.Read Mail.Read.Shared Calendars.Read Calendars.Read.Shared Files.Read.All Sites.Read.All Chat.Read OnlineMeetings.Read";
    for (auto token : scope.split(' ',Qt::SkipEmptyParts)) {
        token.remove(QRegularExpression("^https://graph\\.microsoft\\.com/"));
        if (out.contains(token)) continue;
        if (token != "Calendars.Read.Shared" && token != "Mail.Read.Shared"
            && std::none_of(definitions().cbegin(),definitions().cend(),[&](const Tool &t){ return t.scope == token; }))
            return {};
        out.append(token);
    }
    out.sort();
    return out;
}

bool allowed(const QString &name, const QJsonObject &args, const QJsonObject &registration)
{
    const auto *t = definition(name);
    const auto permissions = scopes(registration);
    if (!t || !permissions.contains(t->scope)) return false;
    if (args.contains("mailbox") && !permissions.contains(t->scope + ".Shared")) return false;
    if (name == "outlook_send_draft" && !permissions.contains("Mail.Read")) return false;
    const auto policy = registration["toolPolicy"].toObject();
    auto permitted = [&](const QString &key) {
        auto rule = policy.value(key);
        return rule.isUndefined() || rule == "ask" || rule == "ask-session" || rule == "allow";
    };
    if (!permitted(name) || !permitted("*")) return false;
    if (name.contains("_read_") && !permitted("read_resource")) return false;
    return true;
}

QList<QJsonObject> tools(const QJsonObject &registration)
{
    QList<QJsonObject> out;
    for (const auto &t : definitions()) {
        if (!allowed(t.name,{},registration)) continue;
        const bool shared = allowed(t.name,{{"mailbox","shared"}},registration);
        out.append({{"name",t.name},{"type","function"},{"description",t.description},
                    {"parameters",schema(t,shared)}});
    }
    return out;
}

Request request(const QString &name, const QJsonObject &a)
{
    const auto *t = definition(name);
    if (!t || !valid(*t,a)) return {};
    Request r;
    QUrlQuery q;
    const auto owner = a.contains("mailbox") ? "/users/" + a["mailbox"].toString() : QString("/me");
    const auto msg = owner + "/messages/" + a["messageId"].toString();
    const auto event = owner + "/events/" + a["eventId"].toString();
    const auto drive = a.contains("driveId") ? "/drives/" + a["driveId"].toString() : QString("/me/drive");
    const auto item = a.contains("itemId") ? "/items/" + a["itemId"].toString() : QString("/root");
    const auto query = a["query"].toString();
    const int limit = a["limit"].toInt(5);
    const QJsonObject body{{"contentType","text"},{"content",a["body"]}};
    const auto to = recipients(a["to"].toArray());
    auto utc = [&](const char *k) {
        return QJsonObject{{"dateTime",a[k].toString().chopped(1)},{"timeZone","UTC"}};
    };
    auto param = [&](QString key, QString value) {
        q.addQueryItem(key,QString::fromLatin1(QUrl::toPercentEncoding(value)));
    };
    auto page = [&] { q.addQueryItem("$top",QString::number(limit)); };
    QString path;
    if (name == Profile) {
        path = owner;
        q.addQueryItem("$select","displayName,mail,userPrincipalName");
    } else if (name == Mail || name == "outlook_read_thread") {
        const auto folder = a["folderId"].toString(a["folderName"].toString("all").toLower());
        path = owner + (folder == "all" ? QString{} : "/mailFolders/" + folder) + "/messages";
        page();
        auto fields = QString("id,conversationId,subject,from,receivedDateTime,sentDateTime,bodyPreview,isRead,hasAttachments");
        if (name != Mail) {
            param("$filter","conversationId eq '" + a["conversationId"].toString() + "'");
            fields += ",body,toRecipients,ccRecipients";
        } else if (query.isEmpty()) {
            q.addQueryItem("$orderby",a["order"] == "oldest" ? "receivedDateTime asc" : "receivedDateTime desc");
        } else {
            if (a["order"] == "oldest") return {};
            param("$search","\"" + query + "\"");
        }
        q.addQueryItem("$select",fields);
    } else if (name == "outlook_list_folders") {
        path = owner + "/mailFolders";
        if (a.contains("folderId")) path += "/" + a["folderId"].toString() + "/childFolders";
        page();
    } else if (name == "outlook_read_message") {
        path = msg;
        q.addQueryItem("$select", a["headersOnly"].toBool() ? "id,internetMessageId,internetMessageHeaders"
            : "id,conversationId,subject,from,toRecipients,ccRecipients,bccRecipients,body,sentDateTime,receivedDateTime,hasAttachments,isDraft,categories");
    } else if (name == "outlook_list_attachments") {
        path = msg + "/attachments";
        q.addQueryItem("$select","id,name,size,contentType,isInline");
        page();
    } else if (name == "outlook_read_attachment") {
        path = msg + "/attachments/" + a["attachmentId"].toString() + "/$value";
        r.download = true;
    } else if (name == "outlook_calendar_search") {
        path = owner + "/calendarView";
        param("startDateTime",a["start"].toString());
        param("endDateTime",a["end"].toString());
        if (!query.isEmpty()) param("$filter","contains(subject,'" + escaped(query) + "')");
        page();
        q.addQueryItem("$orderby","start/dateTime");
    } else if (name == "outlook_read_event") {
        path = event;
    } else if (name == "find_meeting_availability") {
        path = "/me/calendar/getSchedule";
        r.method = "POST";
        r.body = {{"schedules",a["attendees"]},{"startTime",utc("start")},{"endTime",utc("end")},{"availabilityViewInterval",30}};
    } else if (name == "sharepoint_find_site") {
        path = "/sites";
        param("search",query);
        page();
    } else if (name == "sharepoint_list_drives") {
        path = a.contains("siteId") ? "/sites/" + a["siteId"].toString() + "/drives" : QString("/me/drives");
        page();
    } else if (name == "sharepoint_folder_search") {
        path = drive + item + "/children";
        q.addQueryItem("$select","id,name,webUrl,size,file,folder,parentReference,lastModifiedDateTime");
        page();
    } else if (name == "sharepoint_search" || name == "chat_message_search") {
        path = "/search/query";
        r.method = "POST";
        const QJsonObject search{{"entityTypes",QJsonArray{name == "sharepoint_search" ? "driveItem" : "chatMessage"}},
            {"query",QJsonObject{{"queryString",query}}},{"from",0},{"size",limit}};
        r.body = {{"requests",QJsonArray{search}}};
    } else if (name == "sharepoint_read_file") {
        path = drive + item + "/content";
        r.download = true;
    } else if (name == "teams_list_chats") {
        path = "/me/chats";
        q.addQueryItem("$expand","members");
        page();
    } else if (name == "teams_list_messages") {
        path = "/me/chats/" + a["chatId"].toString() + "/messages";
        page();
    } else if (name == "teams_get_meeting") {
        path = "/me/onlineMeetings";
        if (a.contains("joinUrl")) param("$filter","JoinWebUrl eq '" + escaped(a["joinUrl"].toString()) + "'");
        else path += "/" + a["meetingId"].toString();
    } else if (name == "outlook_create_draft" || name == "outlook_update_draft" || name == "outlook_send_mail") {
        const QJsonObject mail{{"subject",a["subject"]},{"body",body},{"toRecipients",to}};
        path = name == "outlook_send_mail" ? "/me/sendMail" : name == "outlook_create_draft" ? "/me/messages" : msg;
        r.method = name == "outlook_update_draft" ? "PATCH" : "POST";
        r.body = name == "outlook_send_mail" ? QJsonObject{{"message",mail},{"saveToSentItems",true}} : mail;
    } else if (name == "outlook_send_draft") {
        path = msg + "/send";
        r.method = "POST";
    } else if (name == "outlook_forward_mail" || name == "outlook_create_reply_draft" || name == "outlook_create_reply_all_draft") {
        path = msg + (name == "outlook_forward_mail" ? "/forward" :
                      name == "outlook_create_reply_draft" ? "/createReply" : "/createReplyAll");
        r.method = "POST";
        r.body = {{"comment",a["body"]}};
        if (name == "outlook_forward_mail") r.body["toRecipients"] = to;
    } else if (name == "outlook_modify_labels" || name == "outlook_mark_read") {
        path = msg;
        r.method = "PATCH";
        const QString key = name == "outlook_mark_read" ? "isRead" : "categories";
        r.body = {{key,a[key]}};
    } else if (name == "outlook_delete_event" || name == "outlook_delete_draft") {
        path = name == "outlook_delete_event" ? event : msg;
        r.method = "DELETE";
    } else if (name == "outlook_respond_to_event") {
        path = event + "/" + a["response"].toString();
        r.method = "POST";
        r.body = {{"comment",a["body"].toString()},{"sendResponse",true}};
    } else if (name == "outlook_update_event" || name == "outlook_create_event") {
        path = name == "outlook_create_event" ? "/me/events" : event;
        r.method = name == "outlook_create_event" ? "POST" : "PATCH";
        if (a.contains("subject")) r.body["subject"] = a["subject"];
        if (a.contains("body")) r.body["body"] = body;
        if (a.contains("attendees")) r.body["attendees"] = recipients(a["attendees"].toArray(),true);
        if (a.contains("location")) r.body["location"] = QJsonObject{{"displayName",a["location"]}};
        if (a.contains("start")) {
            r.body["start"] = utc("start");
            r.body["end"] = utc("end");
        }
    } else return {};
    r.url = QUrl("https://graph.microsoft.com");
    r.url.setPath("/v1.0" + path);
    if (!q.isEmpty()) r.url.setQuery(q);
    return r;
}

QUrl requestUrl(const QString &name, const QJsonObject &args)
{
    return request(name,args).url;
}

static QJsonValue publicFields(const QJsonValue &value, int depth = 0)
{
    if (depth > 14) return {};
    if (value.isArray()) {
        QJsonArray list;
        for (auto v : value.toArray()) list.append(publicFields(v,depth+1));
        return list;
    }
    if (!value.isObject()) return value;
    QJsonObject clean;
    const auto object = value.toObject();
    for (auto i = object.begin(); i != object.end(); ++i) {
        if (i.key().startsWith('@') || i.key().contains("downloadUrl",Qt::CaseInsensitive)
            || i.key() == "contentBytes" || i.key() == "joinMeetingIdSettings") continue;
        clean[i.key()] = publicFields(i.value(),depth+1);
    }
    return clean;
}

bool draftMatches(const QString &tool, const QJsonObject &args, const QJsonObject &draft)
{
    if (!draft.value("isDraft").toBool() || draft.value("id") != args.value("messageId")) return false;
    if (tool != "outlook_send_draft") return true;
    if (draft["subject"] != args["subject"] || draft["hasAttachments"].toBool(true)
        || !draft["ccRecipients"].isArray() || !draft["ccRecipients"].toArray().isEmpty()
        || !draft["bccRecipients"].isArray() || !draft["bccRecipients"].toArray().isEmpty()) return false;
    QJsonArray recipients;
    for (auto v : draft["toRecipients"].toArray())
        recipients.append(v.toObject()["emailAddress"].toObject()["address"]);
    return recipients == args["to"] && draft["body"].toObject()["content"].toString().trimmed()
        == args["body"].toString().trimmed();
}

QJsonObject result(const QString &name, const QJsonObject &response, int limit)
{
    if (name == Profile && response.value("displayName").isString()) {
        const auto mail = response.value("mail").toString();
        return {{"success", true}, {"displayName", response.value("displayName")},
                {"email", mail.isEmpty() ? response.value("userPrincipalName").toString() : mail}};
    }
    if (name != Mail && name != Profile && isTool(name)) {
        if (!writes(name) && response.isEmpty()) return {{"success",false},{"error","Empty Graph response."}};
        QJsonObject out{{"success",true},{"operation",name}};
        if (!response.isEmpty()) out["data"] = publicFields(response);
        if (response.contains("@odata.nextLink")) out["hasMore"] = true;
        if (QJsonDocument(out).toJson(QJsonDocument::Compact).size() > 512*1024)
            return {{"success",false},{"error","Result too large. Request fewer items."}};
        return out;
    }
    if (name != Mail || !response.value("value").isArray())
        return {{"success", false}, {"error", "Unexpected Microsoft Graph response."}};

    QJsonArray messages;
    const auto items = response.value("value").toArray();
    for (const auto &item : items) {
        if (messages.size() >= limit)
            break;
        const auto message = item.toObject();
        const auto sender = message.value("from").toObject().value("emailAddress").toObject();
        messages.append(QJsonObject{
            {"id",message.value("id")},{"conversationId",message.value("conversationId")},
            {"senderName", sender.value("name").toString()}, {"sender", sender.value("address").toString()},
            {"subject", message.value("subject").toString().left(512)},
            {"receivedDateTime", message.value("receivedDateTime").toString()},
            {"sentDateTime", message.value("sentDateTime").toString()},
            {"summary", message.value("bodyPreview").toString().left(512)},
            {"isRead", message.value("isRead").toBool()},
            {"hasAttachments", message.value("hasAttachments").toBool()}});
    }
    return {{"success", true}, {"messages", messages},
            {"hasMore", response.contains("@odata.nextLink") || items.size() > limit}};
}

} // namespace MyChatty::MicrosoftGraph
