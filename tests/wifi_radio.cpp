// Host test: run tests/wifi_radio.sh with the ArduinoJson 7.4.2 src directory.
#include <cassert>
#include <cstring>
#include <cstdint>
#include <string>

#define ZARNITSA_RADIO_OPTIONS
#if defined(ZARNITSA_ZN2500)
#define AUTO_TUNE '0',',','2','4','0','0',',','2','5','0','0',',','0',',','0'
#define CUSTOM_FREQ 2410,2440,0
#else
#define AUTO_TUNE '1','7',',','2','1','0','0',',','2','7','0','0',',','0',',','0'
#endif
bool ZarnitsaGetRadioOverride(uint16_t *values);
#include "../firmware/lib/WIFI/WebOptions.h"
#include "../firmware/lib/OPTIONS/binding_options.h"

static ZarnitsaRadio::Values boot;
static bool hasOverride;

bool ZarnitsaGetRadioOverride(uint16_t *values)
{
    if (hasOverride)
        memcpy(values, boot, sizeof(boot));
    return hasOverride;
}

static JsonDocument parse(const char *text)
{
    JsonDocument doc;
    assert(!deserializeJson(doc, text));
    return doc;
}

static void check(const char *input, bool valid)
{
    ZarnitsaRadio::Values values = {99};
    assert((ZarnitsaRadio::read(parse(input), values) == nullptr) == valid);
    if (!valid)
        assert(values[0] == 99);
}

int main()
{
    assert(BindingOptions::validUid(parse(R"({"uid":[0,1,2,3,4,255],"uid-obf":true})")));
    assert(BindingOptions::validUid(parse(R"({"uid":[0,1,2,3,4,5],"uid-obf":true,"uid-salt":[5,4,3,2,1,0]})")));
    assert(!BindingOptions::validUid(parse(R"({"uid":[0,1,2,3]})")));
    assert(!BindingOptions::validUid(parse(R"({"uid":[0,1,2,3,4,5,6]})")));
    assert(!BindingOptions::validUid(parse(R"({"uid":[0,1,2,3,4,256]})")));
    assert(!BindingOptions::validUid(parse(R"({"uid":[0,1,2,3,4,5],"uid-obf":true,"uid-salt":[0]})")));
    for (unsigned ch = 0; ch < 20; ++ch)
        check(("[" + std::to_string(ch) + ",2400,2480,0,0,0,0]").c_str(),
              !ch || (ch >= 6 && ch <= 12) || ch == 17);
    for (const char *bad : {
        "null", "{}", "[]", "[6,2400,2480,0,0,0]", "[6,2400,2480,0,0,0,0,0]",
        "[true,2400,2480,0,0,0,0]", "[6,\"2400\",2480,0,0,0,0]", "[6,2400.5,2480,0,0,0,0]",
        "[6,2400,2480,-1,0,0,0]", "[65542,2400,2480,0,0,0,0]", "[6,0,0,2400,2480,0,0]",
        "[6,2480,2400,0,0,0,0]", "[6,2400,2480,2410,0,0,0]", "[6,2400,2480,0,0,0,2480]",
        "[6,2400,2480,0,0,2400,2404]", "[6,2400,2404,2400,2404,0,0]"})
        check(bad, false);
#if defined(Regulatory_Domain_EU_CE_2400)
    check("[7,2400,2481,0,0,0,0]", false);
    check("[7,2399,2480,0,0,0,0]", false);
    check("[7,2400,2407,0,0,0,0]", false);
    check("[7,2400,2408,0,0,2400,2480]", true);
#elif defined(ZARNITSA_ZN2500)
    check("[6,2400,2501,0,0,0,0]", false);
    check("[6,2480,2500,0,0,2480,2500]", true);
    check("[6,2400,2409,0,0,0,0]", false);
    check("[6,2400,2410,0,0,2400,2410]", true);
#else
    check("[7,2100,2700,0,0,2100,2700]", true);
    check("[7,2100,2103,2300,2700,0,0]", false);
    check("[7,2100,2104,2696,2700,0,0]", false);
    check("[7,2100,2104,2640,2700,0,0]", true);
    check("[7,2100,2700,2697,2700,0,0]", false);
    check("[7,2400,2475,0,0,0,0]", false); // SYNC already counted
    check("[7,2400,2480,0,0,2400,2475]", false);
    check("[7,2100,2700,0,0,2099,2700]", false);
#endif

    auto options = parse(R"({"uid":[1,2,3,4,5,6],"wifi-password":"synthetic","flash-discriminator":1,"domain":0})");
    const auto original = options;
    JsonDocument info;
    WebOptions::radioInfo(info.to<JsonObject>(), options["zn-radio"]);
    assert(info["active"].isNull() && info["saved"].isNull());
    assert(info["defaults"][1] == info["min"] && info["defaults"][2] == info["max"]);
#if defined(ZARNITSA_ZN2500)
    assert(info["defaults"][0] == 0 && info["defaults"][5] == 2410 && info["defaults"][6] == 2440);
#else
    assert(info["defaults"][0] == 17 && info["defaults"][5] == 0 && info["defaults"][6] == 0);
#endif
    for (const char *bad : {
        R"({"flash-discriminator":1,"zn-radio":null})",
        R"({"flash-discriminator":1,"zn-radio":[5,2400,2480,0,0,0,0]})",
        R"({"flash-discriminator":1,"zn-radio":"reset","domain":1})"})
    {
        auto edit = parse(bad);
        assert(edit["zn-radio"].is<JsonVariant>());
        assert(WebOptions::editRadio(options, edit.as<JsonObjectConst>()));
        assert(options == original);
    }
    auto edit = parse(R"({"flash-discriminator":1,"zn-radio":[7,2400,2480,0,0,2400,2480]})");
    assert(!WebOptions::editRadio(options, edit.as<JsonObjectConst>()));
    WebOptions::radioInfo(info.to<JsonObject>(), options["zn-radio"]);
    assert(info["active"].isNull() && info["saved"] == edit["zn-radio"]);
    auto response = options;
    WebOptions::redact(response);
    assert(response["uid"].isNull() && response["wifi-password"].isNull());
    WebOptions::merge(options, response.as<JsonObjectConst>());
    assert(!ZarnitsaRadio::read(options["zn-radio"], boot));
    hasOverride = true;
    auto reset = parse(R"({"flash-discriminator":1,"zn-radio":"reset"})");
    assert(!WebOptions::editRadio(options, reset.as<JsonObjectConst>()));
    WebOptions::radioInfo(info.to<JsonObject>(), options["zn-radio"]);
    assert(info["active"] == edit["zn-radio"] && info["saved"].isNull());
    assert(options == original);
}
