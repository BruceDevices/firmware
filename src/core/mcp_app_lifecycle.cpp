#include "mcp_app_lifecycle.h"
#include "core/config.h"
#include "core/led_control.h"
#include "modules/bjs_interpreter/interpreter.h"
#include <globals.h>
#include <mbedtls/sha256.h>
#include <freertos/semphr.h>
#include <vector>
namespace {
StaticSemaphore_t mutexStorage;
SemaphoreHandle_t mutex = xSemaphoreCreateMutexStatic(&mutexStorage);
portMUX_TYPE ownershipMux = portMUX_INITIALIZER_UNLOCKED;
bool tracking = false;
void *ownedTask = nullptr;
String owner, themeOwner;
BruceTheme previousTheme; // deliberately NOT a BruceConfig: no credentials copied
BruceTheme appliedTheme;
#ifdef HAS_RGB_LED
int appliedLedBright, appliedLedBlink, appliedLedEffect, appliedLedSpeed, appliedLedDirection;
uint32_t appliedLedColor;
#endif
bool saved = false;
#ifdef HAS_RGB_LED
int ledBright, ledBlink, ledEffect, ledSpeed, ledDirection;
uint32_t ledColor;
#endif
bool fail(String &e, const char *message) { e = message; return false; }
bool safePath(const String &p) {
    return p.startsWith("/") && p.indexOf("..") < 0 && p.indexOf('\\') < 0 && p.length() < 256;
}
bool hashFile(FS &fs, const String &p, String &hex) {
    hex="";
    File f = fs.open(p, FILE_READ);
    if (!f || f.isDirectory() || f.size()>5*1024*1024) return false;
    mbedtls_sha256_context ctx; mbedtls_sha256_init(&ctx);
    if(mbedtls_sha256_starts(&ctx, 0)!=0) { mbedtls_sha256_free(&ctx); return false; }
    unsigned char b[512], out[32];
    while (f.available()) {
        int n = f.read(b, sizeof(b));
        if (n <= 0) { mbedtls_sha256_free(&ctx); return false; }
        if(mbedtls_sha256_update(&ctx, b, n)!=0) { mbedtls_sha256_free(&ctx); return false; }
    }
    int hashResult=mbedtls_sha256_finish(&ctx, out); mbedtls_sha256_free(&ctx);
    if(hashResult!=0) return false;
    for (auto c: out) { char pair[3]; snprintf(pair, sizeof(pair), "%02x", c); hex += pair; }
    return true;
}
bool digest(FS &fs,const String &p,String expected) {
    if(expected.length()!=64) return false;
    String actual; expected.toLowerCase();
    return hashFile(fs,p,actual) && actual==expected;
}
bool compatibility(JsonObjectConst app, JsonObjectConst args, String &e) {
    if (app["compatibility_incompatible"] | false) return fail(e,"device_incompatible");
    String size=app["compatibility"]["screen_size"] | "";
    if (!size.isEmpty()) {
        String actual=String(tft.width())+"x"+String(tft.height());
        // Generator must normalize reviewed screen metadata to WxH; do not guess.
        if(size!=actual) return fail(e,"screen_size_mismatch_or_unrecognized");
    }
    if(app["board_constraints"].is<JsonArrayConst>() && app["board_constraints"].size()) {
#ifdef DEVICE_NAME
        String board=DEVICE_NAME;
#else
        String board="undefined";
#endif
        board.toLowerCase();
        String normalized;
        for(unsigned j=0;j<board.length();++j) if(isalnum(board[j])) normalized+=board[j];
        if(normalized.startsWith("lilygo")) normalized=normalized.substring(6);
        bool matched=false;
        for(JsonVariantConst constraint:app["board_constraints"].as<JsonArrayConst>()) {
            String expected=constraint.as<String>();
            if(expected.endsWith("*")) matched |= normalized.startsWith(expected.substring(0,expected.length()-1));
            else matched |= normalized==expected;
        }
        if(!matched) return fail(e,"device_incompatible_with_source_restriction");
    }
    // Raw device strings are not positive proof beyond reviewed constraints.
    if (!(app["compatibility_verified"] | false) && !(args["allow_unverified_compatibility"] | false))
        return fail(e,"compatibility_unverified: explicit allow_unverified_compatibility required");
    return true;
}
struct Install { FS *fs=nullptr; String entry; bool identity=true; };
bool resolve(JsonObjectConst app, JsonObjectConst args, Install &out, String &e, bool theme) {
    auto files = app["files"].as<JsonArrayConst>();
    if (files.isNull() || files.size()==0 || files.size()>128) return fail(e,"missing_or_unbounded_file_metadata");
    unsigned candidates=0;
    for (FS *fs: {static_cast<FS *>(&LittleFS),static_cast<FS *>(&SD)}) {
        if (fs==&SD && !sdcardMounted) continue;
        bool all=true, any=false, identity=true; String entry;
        for (JsonObjectConst file: files) {
            String p=file["install_path"] | "";
            if (!safePath(p)) return fail(e,"invalid_install_path");
            File f=fs->open(p,FILE_READ);
            bool exists=f && !f.isDirectory() && f.size()>0;
            any |= exists; all &= exists;
            if (exists) {
                String hash=file["sha256"] | "";
                if (hash.isEmpty()) identity=false;
                else if (!digest(*fs,p,hash)) return fail(e,"pinned_file_digest_mismatch");
            }
            bool isEntry=theme ? p.endsWith(".json") : (p.endsWith(".js") || p.endsWith(".bjs"));
            if (isEntry) { if (!entry.isEmpty()) return fail(e,"multiple_entrypoints_unsupported"); entry=p; }
        }
        if (any && !all) return fail(e,"partial_installation");
        if (all && !entry.isEmpty()) { ++candidates; out.fs=fs; out.entry=entry; out.identity=identity; }
    }
    if (candidates!=1) return fail(e,candidates ? "ambiguous_filesystems" : "not_installed");
    if (!out.identity && (theme || !(args["attest_installed_variant"] | false)))
        return fail(e,"variant_identity_unverified: pinned hashes or explicit attestation required");
    return true;
}

struct PriorFile { String path, sha; };
std::vector<PriorFile> priorFiles;
bool capturePrior(String &e) {
    priorFiles.clear();
    if(previousTheme.themePath.isEmpty() && previousTheme.theme.fs==0) return true;
    FS *fs=previousTheme.themeFS();
    auto capture=[&](const String &p) {
        if(p.isEmpty()) return true;
        if(priorFiles.size()>=21 || !safePath(p)) return false;
        String sha; if(!hashFile(*fs,p,sha)) return false;
        priorFiles.push_back({p,sha}); return true;
    };
    if(!capture(previousTheme.themePath)) return fail(e,"prior_theme_snapshot_failed");
    if(!capture(previousTheme.theme.paths.wifi)) return fail(e,"prior_asset_snapshot_failed");
    if(!capture(previousTheme.theme.paths.ble)) return fail(e,"prior_asset_snapshot_failed");
    if(!capture(previousTheme.theme.paths.ethernet)) return fail(e,"prior_asset_snapshot_failed");
    if(!capture(previousTheme.theme.paths.rf)) return fail(e,"prior_asset_snapshot_failed");
    if(!capture(previousTheme.theme.paths.rfid)) return fail(e,"prior_asset_snapshot_failed");
    if(!capture(previousTheme.theme.paths.fm)) return fail(e,"prior_asset_snapshot_failed");
    if(!capture(previousTheme.theme.paths.ir)) return fail(e,"prior_asset_snapshot_failed");
    if(!capture(previousTheme.theme.paths.files)) return fail(e,"prior_asset_snapshot_failed");
    if(!capture(previousTheme.theme.paths.gps)) return fail(e,"prior_asset_snapshot_failed");
    if(!capture(previousTheme.theme.paths.nrf)) return fail(e,"prior_asset_snapshot_failed");
    if(!capture(previousTheme.theme.paths.interpreter)) return fail(e,"prior_asset_snapshot_failed");
    if(!capture(previousTheme.theme.paths.others)) return fail(e,"prior_asset_snapshot_failed");
    if(!capture(previousTheme.theme.paths.clock)) return fail(e,"prior_asset_snapshot_failed");
    if(!capture(previousTheme.theme.paths.connect)) return fail(e,"prior_asset_snapshot_failed");
    if(!capture(previousTheme.theme.paths.config)) return fail(e,"prior_asset_snapshot_failed");
    if(!capture(previousTheme.theme.paths.boot_img)) return fail(e,"prior_asset_snapshot_failed");
    if(!capture(previousTheme.theme.paths.boot_sound)) return fail(e,"prior_asset_snapshot_failed");
    if(!capture(previousTheme.theme.paths.lora)) return fail(e,"prior_asset_snapshot_failed");
    if(!capture(previousTheme.theme.paths.wire)) return fail(e,"prior_asset_snapshot_failed");
    return true;
}
bool imageHeader(File &f) {
    uint8_t h[32]={}; if(f.read(h,sizeof(h))!=sizeof(h)) return false;
    uint32_t w=0,hgt=0;
    const uint8_t png[]={137,80,78,71,13,10,26,10};
    if(memcmp(h,png,8)==0 && memcmp(h+12,"IHDR",4)==0 && h[8]==0 && h[9]==0 && h[10]==0 && h[11]==13) {
        for(int n=16;n<20;++n) w=(w<<8)|h[n];
        for(int n=20;n<24;++n) hgt=(hgt<<8)|h[n];
    } else if(memcmp(h,"GIF87a",6)==0 || memcmp(h,"GIF89a",6)==0) {
        w=h[6]|(h[7]<<8); hgt=h[8]|(h[9]<<8);
    } else return false; // Unsupported formats, including raw BIN, fail closed.
    return w>0 && hgt>0 && w<=uint32_t(tft.width()) && hgt<=uint32_t(tft.height());
}
bool validateTheme(Install &i, JsonObjectConst app, String &e) {
    File f=i.fs->open(i.entry,FILE_READ);
    if (!f || f.size()>65536) return fail(e,"theme_json_size_invalid");
    JsonDocument doc;
    if (deserializeJson(doc,f) || !doc.is<JsonObject>()) return fail(e,"theme_json_invalid");
    const char *assets[]={"wifi","ble","ethernet","rf","rfid","fm","ir","files","gps","nrf","interpreter","others","clock","connect","config","boot_img","boot_sound","lora","wire"};
    String base=i.entry.substring(0,i.entry.lastIndexOf('/')+1);
    for (const char *key: assets) {
        if (doc[key].isNull()) continue;
        if (!doc[key].is<const char *>()) return fail(e,"theme_asset_path_invalid");
        String relative=doc[key].as<String>();
        if (relative.isEmpty() || relative.startsWith("/") || !safePath(base+relative)) return fail(e,"theme_asset_path_invalid");
        bool pinned=false;
        for(JsonObjectConst declared:app["files"].as<JsonArrayConst>())
            if(String(declared["install_path"] | "")==base+relative && digest(*i.fs,base+relative,declared["sha256"] | "")) pinned=true;
        if(!pinned) return fail(e,"theme_asset_not_pinned");
        File asset=i.fs->open(base+relative,FILE_READ);
        if (!asset || asset.isDirectory() || asset.size()==0) return fail(e,"theme_asset_missing");
        if (String(key)!="boot_sound") {
            if(asset.size()<64 || asset.size()>500*1024) return fail(e,"theme_asset_size_invalid");
            String suffix=relative; suffix.toLowerCase();
            uint8_t signature[8]={};
            if(asset.read(signature,8)!=8 || !asset.seek(0)) return fail(e,"theme_image_read_failed");
            const uint8_t pngSignature[]={137,80,78,71,13,10,26,10};
            bool extensionMatches=(suffix.endsWith(".png") && memcmp(signature,pngSignature,8)==0)
                || (suffix.endsWith(".gif") && (memcmp(signature,"GIF87a",6)==0 || memcmp(signature,"GIF89a",6)==0));
            if(!extensionMatches) return fail(e,"theme_image_extension_signature_mismatch_or_unsupported");
            if(!imageHeader(asset)) return fail(e,"theme_image_signature_dimensions_unsupported_or_invalid");
        }
    }
    for (const char *key: {"priColor","secColor","bgColor","ledColor"}) {
        if (doc[key].isNull()) continue;
        if (!doc[key].is<const char *>()) return fail(e,"theme_color_invalid");
        String c=doc[key].as<String>(); if(c.startsWith("0x")) c=c.substring(2);
        if(c.isEmpty() || c.length()>(String(key)=="ledColor" ? 6:4)) return fail(e,"theme_color_invalid");
        for(unsigned n=0;n<c.length();++n) if(!isxdigit(c[n])) return fail(e,"theme_color_invalid");
    }
    struct Range { const char *key; int lo,hi; };
#ifdef HAS_ENCODER_LED
    const int maxSpeed=11;
#else
    const int maxSpeed=10;
#endif
    Range ranges[]={{"ledBright",0,100},{"ledEffect",0,9},{"ledEffectSpeed",0,maxSpeed},{"ledEffectDirection",-1,1},{"gifDuration",0,600000},{"border",0,1},{"label",0,1}};
    for(auto range:ranges) {
        auto v=doc[range.key]; if(v.isNull()) continue;
        bool booleanFlag=(String(range.key)=="border" || String(range.key)=="label") && v.is<bool>();
        if((!v.is<int>() && !booleanFlag) || v.as<int>()<range.lo || v.as<int>()>range.hi || (String(range.key)=="ledEffectDirection" && v.as<int>()==0)) return fail(e,"theme_numeric_range_invalid");
    }
    return true;
}
bool equalTheme(const BruceTheme &a,const BruceTheme &b) {
    if(a.themePath!=b.themePath || a.theme.fs!=b.theme.fs || a.priColor!=b.priColor || a.secColor!=b.secColor || a.bgColor!=b.bgColor || a.theme.border!=b.theme.border || a.theme.label!=b.theme.label || a.theme.gifDuration!=b.theme.gifDuration) return false;
    if(a.theme.wifi!=b.theme.wifi || a.theme.paths.wifi!=b.theme.paths.wifi) return false;
    if(a.theme.ble!=b.theme.ble || a.theme.paths.ble!=b.theme.paths.ble) return false;
    if(a.theme.ethernet!=b.theme.ethernet || a.theme.paths.ethernet!=b.theme.paths.ethernet) return false;
    if(a.theme.rf!=b.theme.rf || a.theme.paths.rf!=b.theme.paths.rf) return false;
    if(a.theme.rfid!=b.theme.rfid || a.theme.paths.rfid!=b.theme.paths.rfid) return false;
    if(a.theme.fm!=b.theme.fm || a.theme.paths.fm!=b.theme.paths.fm) return false;
    if(a.theme.ir!=b.theme.ir || a.theme.paths.ir!=b.theme.paths.ir) return false;
    if(a.theme.files!=b.theme.files || a.theme.paths.files!=b.theme.paths.files) return false;
    if(a.theme.gps!=b.theme.gps || a.theme.paths.gps!=b.theme.paths.gps) return false;
    if(a.theme.nrf!=b.theme.nrf || a.theme.paths.nrf!=b.theme.paths.nrf) return false;
    if(a.theme.interpreter!=b.theme.interpreter || a.theme.paths.interpreter!=b.theme.paths.interpreter) return false;
    if(a.theme.others!=b.theme.others || a.theme.paths.others!=b.theme.paths.others) return false;
    if(a.theme.clock!=b.theme.clock || a.theme.paths.clock!=b.theme.paths.clock) return false;
    if(a.theme.connect!=b.theme.connect || a.theme.paths.connect!=b.theme.paths.connect) return false;
    if(a.theme.config!=b.theme.config || a.theme.paths.config!=b.theme.paths.config) return false;
    if(a.theme.boot_img!=b.theme.boot_img || a.theme.paths.boot_img!=b.theme.paths.boot_img) return false;
    if(a.theme.boot_sound!=b.theme.boot_sound || a.theme.paths.boot_sound!=b.theme.paths.boot_sound) return false;
    if(a.theme.lora!=b.theme.lora || a.theme.paths.lora!=b.theme.paths.lora) return false;
    if(a.theme.wire!=b.theme.wire || a.theme.paths.wire!=b.theme.paths.wire) return false;
    return true;
}
bool restoredExactly() {
    bool ok=equalTheme(bruceConfig,previousTheme);
#ifdef HAS_RGB_LED
    ok &= bruceConfig.ledBright==ledBright && bruceConfig.ledColor==ledColor && bruceConfig.ledBlinkEnabled==ledBlink && bruceConfig.ledEffect==ledEffect && bruceConfig.ledEffectSpeed==ledSpeed && bruceConfig.ledEffectDirection==ledDirection;
#endif
    return ok;
}
void restore() {
    static_cast<BruceTheme &>(bruceConfig)=previousTheme;
#ifdef HAS_RGB_LED
    bruceConfig.ledBright=ledBright; bruceConfig.ledColor=ledColor; bruceConfig.ledBlinkEnabled=ledBlink;
    bruceConfig.ledEffect=ledEffect; bruceConfig.ledEffectSpeed=ledSpeed; bruceConfig.ledEffectDirection=ledDirection;
    ledSetup();
#endif
}
}
void mcpAppLifecycleEnableOwnershipTracking() { tracking=true; }
void mcpAppLifecycleInterpreterStopped(void *task) {
    portENTER_CRITICAL(&ownershipMux);
    if (ownedTask==task) ownedTask=nullptr;
    portEXIT_CRITICAL(&ownershipMux);
}
bool handleMcpAppLifecycle(JsonObjectConst app, JsonObjectConst args, JsonDocument &result, String &error) {
    result.clear(); error="";
    if (!mutex || xSemaphoreTake(mutex,pdMS_TO_TICKS(100))!=pdTRUE) return fail(error,"lifecycle_busy");
    struct Unlock { ~Unlock(){ xSemaphoreGive(mutex); } } unlock;
    String action=args["action"] | "", id=app["app_id"] | "";
    if(id.isEmpty()) return fail(error,"missing_app_id");
    bool theme=String(app["category"] | "")=="Themes";
#if !defined(LITE_VERSION) && !defined(DISABLE_INTERPRETER)
    if(theme && (action=="apply_theme" || action=="revert_theme") && interpreterTaskHandler) return fail(error,"interpreter_busy");
#endif
    if(action=="revert_theme") {
        if(!saved || themeOwner!=id) return fail(error,"no_owned_theme_snapshot");
        if(!equalTheme(bruceConfig,appliedTheme)) return fail(error,"theme_changed_outside_owned_session");
#ifdef HAS_RGB_LED
        if(bruceConfig.ledBright!=appliedLedBright || bruceConfig.ledColor!=appliedLedColor || bruceConfig.ledBlinkEnabled!=appliedLedBlink || bruceConfig.ledEffect!=appliedLedEffect || bruceConfig.ledEffectSpeed!=appliedLedSpeed || bruceConfig.ledEffectDirection!=appliedLedDirection) return fail(error,"led_changed_outside_owned_session");
#endif
        if(previousTheme.theme.fs && (!previousTheme.themeFS()->exists(previousTheme.themePath))) return fail(error,"prior_theme_missing");
        for(const auto &f:priorFiles) if(!digest(*previousTheme.themeFS(),f.path,f.sha)) return fail(error,"prior_theme_assets_changed_revert_refused");
        restore(); if(!restoredExactly()) return fail(error,"theme_revert_readback_failed");
        saved=false; themeOwner=""; priorFiles.clear();
        result["status"]="reverted_in_memory"; result["persistent"]=false; return true;
    }
    if(action=="ui_key" || action=="stop_ui") {
#if !defined(LITE_VERSION) && !defined(DISABLE_INTERPRETER)
        portENTER_CRITICAL(&ownershipMux); bool owns=tracking && ownedTask && ownedTask==interpreterTaskHandler; portEXIT_CRITICAL(&ownershipMux);
        if(!owns || owner!=id) return fail(error,"no_matching_owned_interpreter");
        if(action=="stop_ui") { interpreter_state=-1; result["status"]="stop_requested"; return true; }
        if(interpreter_state!=2) return fail(error,"ui_not_running");
        String key=args["key"] | ""; bool allowed=false;
        for(JsonVariantConst k:app["ui_keys"].as<JsonArrayConst>()) if(k.as<String>()==key) allowed=true;
        if(!allowed) return fail(error,"key_not_source_reviewed");
        volatile bool *flag=nullptr;
        if(key=="next") flag=&NextPress; else if(key=="prev") flag=&PrevPress;
        else if(key=="up") flag=&UpPress; else if(key=="down") flag=&DownPress;
        else if(key=="select") flag=&SelPress; else if(key=="esc") flag=&EscPress;
        if(!flag) return fail(error,"unsupported_native_key");
        *flag=true; AnyKeyPress=true; SerialCmdPress=true;
        result["status"]="key_queued"; return true;
#else
        return fail(error,"interpreter_disabled");
#endif
    }
    if(!String(app["blocked_reason"] | "").isEmpty()) return fail(error,"source_blocked");
    // Known malformed pinned source must never be applied even with compatibility overrides.
    String name=app["name"] | ""; name.toLowerCase();
    if(theme && name.indexOf("mad shark")>=0) return fail(error,"known_invalid_theme");
    if(!compatibility(app,args,error)) return false;
    Install i;
    if(!resolve(app,args,i,error,theme)) return false;
    result["filesystem"]=i.fs==&SD ? "SD":"LittleFS"; result["path"]=i.entry;
    result["identity"]=i.identity ? "pinned_sha256":"user_attested";
    if(action=="inspect_installation") { result["status"]="installed"; return true; }
    if(theme && (action=="validate_theme" || action=="apply_theme")) {
        if(!validateTheme(i,app,error)) return false;
        if(action=="validate_theme") { result["status"]="validated"; result["image_validation"]="pinned_signature_and_header_dimensions_not_full_decode"; return true; }
        if(saved) return fail(error,"revert_existing_theme_first");
        previousTheme=static_cast<BruceTheme &>(bruceConfig);
        if(!capturePrior(error)) return false;
#ifdef HAS_RGB_LED
        ledBright=bruceConfig.ledBright; ledColor=bruceConfig.ledColor; ledBlink=bruceConfig.ledBlinkEnabled;
        ledEffect=bruceConfig.ledEffect; ledSpeed=bruceConfig.ledEffectSpeed; ledDirection=bruceConfig.ledEffectDirection;
#endif
        bruceConfig.removeTheme();
        if(!bruceConfig.openThemeFile(i.fs,i.entry,true)) { restore(); return fail(error,"theme_apply_failed_rolled_back"); }
        if(bruceConfig.themePath!=i.entry || bruceConfig.themeFS()!=i.fs) { restore(); return fail(error,"theme_apply_verification_failed"); }
        JsonDocument expected; File verify=i.fs->open(i.entry,FILE_READ);
        if(!verify || deserializeJson(expected,verify)) { restore(); return fail(error,"theme_apply_readback_parse_failed"); }
        bool matches=true;
        matches &= bruceConfig.priColor==(expected["priColor"].isNull() ? previousTheme.priColor : uint16_t(strtoul(expected["priColor"].as<const char *>(),nullptr,16)));
        matches &= bruceConfig.secColor==(expected["secColor"].isNull() ? previousTheme.secColor : uint16_t(strtoul(expected["secColor"].as<const char *>(),nullptr,16)));
        matches &= bruceConfig.bgColor==(expected["bgColor"].isNull() ? previousTheme.bgColor : uint16_t(strtoul(expected["bgColor"].as<const char *>(),nullptr,16)));
#ifdef HAS_RGB_LED
        matches &= bruceConfig.ledBright==(expected["ledBright"].isNull() ? ledBright : expected["ledBright"].as<int>());
        matches &= bruceConfig.ledEffect==(expected["ledEffect"].isNull() ? ledEffect : expected["ledEffect"].as<int>());
        matches &= bruceConfig.ledEffectSpeed==(expected["ledEffectSpeed"].isNull() ? ledSpeed : expected["ledEffectSpeed"].as<int>());
        matches &= bruceConfig.ledEffectDirection==(expected["ledEffectDirection"].isNull() ? ledDirection : expected["ledEffectDirection"].as<int>());
        matches &= bruceConfig.ledColor==(expected["ledColor"].isNull() ? ledColor : uint32_t(strtoul(expected["ledColor"].as<const char *>(),nullptr,16)));
        matches &= bruceConfig.ledBlinkEnabled==ledBlink;
#endif
        matches &= bruceConfig.theme.border==(expected["border"].isNull() ? true : expected["border"].as<int>());
        matches &= bruceConfig.theme.label==(expected["label"].isNull() ? true : expected["label"].as<int>());
        matches &= bruceConfig.theme.gifDuration==(expected["gifDuration"].isNull() ? 0 : expected["gifDuration"].as<int>());
        matches &= bruceConfig.theme.wifi==!expected["wifi"].isNull();
        if(!expected["wifi"].isNull()) matches &= bruceConfig.theme.paths.wifi==i.entry.substring(0,i.entry.lastIndexOf('/')+1)+expected["wifi"].as<String>();
        matches &= bruceConfig.theme.ble==!expected["ble"].isNull();
        if(!expected["ble"].isNull()) matches &= bruceConfig.theme.paths.ble==i.entry.substring(0,i.entry.lastIndexOf('/')+1)+expected["ble"].as<String>();
        matches &= bruceConfig.theme.ethernet==!expected["ethernet"].isNull();
        if(!expected["ethernet"].isNull()) matches &= bruceConfig.theme.paths.ethernet==i.entry.substring(0,i.entry.lastIndexOf('/')+1)+expected["ethernet"].as<String>();
        matches &= bruceConfig.theme.rf==!expected["rf"].isNull();
        if(!expected["rf"].isNull()) matches &= bruceConfig.theme.paths.rf==i.entry.substring(0,i.entry.lastIndexOf('/')+1)+expected["rf"].as<String>();
        matches &= bruceConfig.theme.rfid==!expected["rfid"].isNull();
        if(!expected["rfid"].isNull()) matches &= bruceConfig.theme.paths.rfid==i.entry.substring(0,i.entry.lastIndexOf('/')+1)+expected["rfid"].as<String>();
        matches &= bruceConfig.theme.fm==!expected["fm"].isNull();
        if(!expected["fm"].isNull()) matches &= bruceConfig.theme.paths.fm==i.entry.substring(0,i.entry.lastIndexOf('/')+1)+expected["fm"].as<String>();
        matches &= bruceConfig.theme.ir==!expected["ir"].isNull();
        if(!expected["ir"].isNull()) matches &= bruceConfig.theme.paths.ir==i.entry.substring(0,i.entry.lastIndexOf('/')+1)+expected["ir"].as<String>();
        matches &= bruceConfig.theme.files==!expected["files"].isNull();
        if(!expected["files"].isNull()) matches &= bruceConfig.theme.paths.files==i.entry.substring(0,i.entry.lastIndexOf('/')+1)+expected["files"].as<String>();
        matches &= bruceConfig.theme.gps==!expected["gps"].isNull();
        if(!expected["gps"].isNull()) matches &= bruceConfig.theme.paths.gps==i.entry.substring(0,i.entry.lastIndexOf('/')+1)+expected["gps"].as<String>();
        matches &= bruceConfig.theme.nrf==!expected["nrf"].isNull();
        if(!expected["nrf"].isNull()) matches &= bruceConfig.theme.paths.nrf==i.entry.substring(0,i.entry.lastIndexOf('/')+1)+expected["nrf"].as<String>();
        matches &= bruceConfig.theme.interpreter==!expected["interpreter"].isNull();
        if(!expected["interpreter"].isNull()) matches &= bruceConfig.theme.paths.interpreter==i.entry.substring(0,i.entry.lastIndexOf('/')+1)+expected["interpreter"].as<String>();
        matches &= bruceConfig.theme.others==!expected["others"].isNull();
        if(!expected["others"].isNull()) matches &= bruceConfig.theme.paths.others==i.entry.substring(0,i.entry.lastIndexOf('/')+1)+expected["others"].as<String>();
        matches &= bruceConfig.theme.clock==!expected["clock"].isNull();
        if(!expected["clock"].isNull()) matches &= bruceConfig.theme.paths.clock==i.entry.substring(0,i.entry.lastIndexOf('/')+1)+expected["clock"].as<String>();
        matches &= bruceConfig.theme.connect==!expected["connect"].isNull();
        if(!expected["connect"].isNull()) matches &= bruceConfig.theme.paths.connect==i.entry.substring(0,i.entry.lastIndexOf('/')+1)+expected["connect"].as<String>();
        matches &= bruceConfig.theme.config==!expected["config"].isNull();
        if(!expected["config"].isNull()) matches &= bruceConfig.theme.paths.config==i.entry.substring(0,i.entry.lastIndexOf('/')+1)+expected["config"].as<String>();
        matches &= bruceConfig.theme.boot_img==!expected["boot_img"].isNull();
        if(!expected["boot_img"].isNull()) matches &= bruceConfig.theme.paths.boot_img==i.entry.substring(0,i.entry.lastIndexOf('/')+1)+expected["boot_img"].as<String>();
        matches &= bruceConfig.theme.boot_sound==!expected["boot_sound"].isNull();
        if(!expected["boot_sound"].isNull()) matches &= bruceConfig.theme.paths.boot_sound==i.entry.substring(0,i.entry.lastIndexOf('/')+1)+expected["boot_sound"].as<String>();
        matches &= bruceConfig.theme.lora==!expected["lora"].isNull();
        if(!expected["lora"].isNull()) matches &= bruceConfig.theme.paths.lora==i.entry.substring(0,i.entry.lastIndexOf('/')+1)+expected["lora"].as<String>();
        matches &= bruceConfig.theme.wire==!expected["wire"].isNull();
        if(!expected["wire"].isNull()) matches &= bruceConfig.theme.paths.wire==i.entry.substring(0,i.entry.lastIndexOf('/')+1)+expected["wire"].as<String>();
        if(!matches) { restore(); return fail(error,"theme_apply_field_readback_failed"); }
        appliedTheme=static_cast<BruceTheme &>(bruceConfig);
#ifdef HAS_RGB_LED
        appliedLedBright=bruceConfig.ledBright; appliedLedColor=bruceConfig.ledColor; appliedLedBlink=bruceConfig.ledBlinkEnabled;
        appliedLedEffect=bruceConfig.ledEffect; appliedLedSpeed=bruceConfig.ledEffectSpeed; appliedLedDirection=bruceConfig.ledEffectDirection;
#endif
        saved=true; themeOwner=id; result["image_validation"]="pinned_signature_and_header_dimensions_not_full_decode"; result["status"]="applied_in_memory"; result["persistent"]=false; return true;
    }
    if(!theme && action=="launch_ui") {
#if !defined(LITE_VERSION) && !defined(DISABLE_INTERPRETER)
        if(!tracking) return fail(error,"ownership_stop_hook_not_integrated");
        if(interpreterTaskHandler!=nullptr || interpreter_state>0) return fail(error,"interpreter_busy");
        // Main/UI task serialization is mandatory: native launcher mutates global script buffers.
        if(!run_bjs_script_headless(*i.fs,i.entry) || !interpreterTaskHandler) return fail(error,"interpreter_launch_failed");
        portENTER_CRITICAL(&ownershipMux); ownedTask=interpreterTaskHandler; portEXIT_CRITICAL(&ownershipMux);
        owner=id; result["status"]="launch_queued"; result["running"]=false; return true;
#else
        return fail(error,"interpreter_disabled");
#endif
    }
    return fail(error,"unsupported_category_action");
}
