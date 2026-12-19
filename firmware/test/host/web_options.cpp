// Standalone host check, from firmware/:
// c++ -std=c++11 -I/path/to/ArduinoJson/src test/host/web_options.cpp -o /tmp/web-options && /tmp/web-options
#include "../../lib/WIFI/WebOptions.h"
#include <cassert>
#include <string>

static JsonDocument parse(const char *text)
{
    JsonDocument doc;
    assert(!deserializeJson(doc, text));
    return doc;
}

static void edit(JsonDocument &options, const char *text)
{
    const auto changes = parse(text);
    WebOptions::merge(options, changes.as<JsonObjectConst>());
    assert(!options.overflowed());
}

int main()
{
    auto stored = parse(R"({"flash-discriminator":123,"uid":[1,2,3,4,5,6],"wifi-ssid":"demo","wifi-password":"synthetic","domain":0,"customised":false})");
    auto response = stored;
    response["uid-obf"] = true;
    response["uid-salt"] = true;
    WebOptions::redact(response);
    std::string body;
    serializeJson(response, body);
    assert(body.find("uid") == std::string::npos);
    assert(body.find("password") == std::string::npos);
    assert(body.find("synthetic") == std::string::npos);
    assert(response["wifi-ssid"] == "demo");
    assert(response["flash-discriminator"] == 123);

    // Round trip the redacted response and then edit a single field.
    response["domain"] = 2;
    WebOptions::merge(stored, response.as<JsonObjectConst>());
    assert(stored["domain"] == 2);
    edit(stored, R"({"customised":true,"uid":[],"wifi-password":"","uid-obf":true})");
    assert(stored["customised"] == true);
    assert(stored["uid-obf"].isNull());
    assert(stored["uid"][5] == 6);
    assert(stored["wifi-password"] == "synthetic");

    // A later edit before reboot must preserve the new binding and credentials.
    edit(stored, R"({"uid":[10,11,12,13,14,15],"wifi-password":"replacement"})");
    edit(stored, R"({"domain":1})");
    assert(stored["uid"].size() == 6);
    assert(stored["uid"][0] == 10 && stored["uid"][5] == 15);
    assert(stored["wifi-password"] == "replacement");
    edit(stored, R"({"uid":[1,2,3,256]})");
    assert(stored["uid"][5] == 15);

    uint8_t rxUid[6] = {};
    assert(!WebOptions::readUid(response["uid"], rxUid));
    assert(!WebOptions::readUid(parse("[]"), rxUid));
    assert(!WebOptions::readUid(parse("[1,2,3,-1]"), rxUid));
    assert(WebOptions::readUid(parse("[7,8,9,10]"), rxUid));
    assert(rxUid[0] == 0 && rxUid[1] == 0 && rxUid[2] == 7 && rxUid[5] == 10);

    assert(!strcmp(WebOptions::homePassword("demo", "", "demo", "old"), "old"));
    assert(!strcmp(WebOptions::homePassword("demo", "new", "demo", "old"), "new"));
    assert(!strcmp(WebOptions::homePassword("other", "", "demo", "old"), ""));
}
