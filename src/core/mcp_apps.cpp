#include "mcp_apps.h"
#include "mcp_json.h"
#include "mcp_schema.h"
#include "mcp_app_registry.generated.h"
#include "core/mcp_app_lifecycle.h"
#include "modules/bjs_interpreter/mcp_feature_runtime.h"
#include "mcp.h"
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

namespace {
StaticSemaphore_t jobMutexStorage;
SemaphoreHandle_t jobMutex = xSemaphoreCreateMutexStatic(&jobMutexStorage);
TaskHandle_t uiTask = nullptr;
bool processing = false;
enum State { APP_JOB_IDLE, APP_JOB_PENDING, APP_JOB_RUNNING, APP_JOB_DONE };
struct Job {
    State state = APP_JOB_IDLE;
    uint32_t id = 0;
    String tool, action, parameters, result, error;
    bool ok = false;
} job;

bool lockJob() { return jobMutex && xSemaphoreTake(jobMutex, pdMS_TO_TICKS(100)) == pdTRUE; }
const McpAppDescriptor *findApp(const String &name) {
    for (size_t i=0;i<kMcpAppCount;++i) if (name==kMcpApps[i].name) return &kMcpApps[i];
    return nullptr;
}
const McpAppAction *findAction(const String &tool,const String &action) {
    for (size_t i=0;i<kMcpAppActionCount;++i)
        if (tool==kMcpAppActions[i].tool && action==kMcpAppActions[i].action) return &kMcpAppActions[i];
    return nullptr;
}
String packResult(bool ok,const String &result,const String &error) {
    return mcpTextResult(ok ? result : error, !ok);
}
String statusResult(const char *status,uint32_t id) {
    JsonDocument doc;doc["status"]=status;doc["job_id"]=id;
    String out;serializeJson(doc,out);return mcpTextResult(out,false);
}
bool execute(const String &tool,const String &action,const String &parameters,String &result,String &error) {
    const auto *app=findApp(tool);const auto *binding=findAction(tool,action);
    if(!app || !binding) { error="Unknown app action";return false; }
    JsonDocument params,schema,metadata;
    if(deserializeJson(params,parameters) || deserializeJson(schema,binding->schema)) { error="Invalid app parameters or compiled schema";return false; }
    if(!mcpValidateArguments(params.as<JsonVariantConst>(),schema.as<JsonObjectConst>(),error)) return false;
    if(String(binding->kind)=="lifecycle") {
        if(deserializeJson(metadata,app->metadata)) { error="Invalid compiled app metadata";return false; }
        params["action"]=action;
        JsonDocument output;
        if(!handleMcpAppLifecycle(metadata.as<JsonObjectConst>(),params.as<JsonObjectConst>(),output,error)) return false;
        serializeJson(output,result);return true;
    }
    if(String(binding->kind)!="feature") { error="App action is not executable";return false; }
    String feature,scriptPath="/scripts/__mcp_feature.js";
    if(deserializeJson(metadata,app->metadata)) { error="Invalid compiled app metadata";return false; }
    for(JsonObjectConst file:metadata["files"].as<JsonArrayConst>()) {
        String path=file["install_path"] | "";
        if(path.endsWith(".js") || path.endsWith(".bjs")) { scriptPath=path;break; }
    }
    metadata.clear();schema.clear();params.clear();
    if(!evaluateMcpFeature(binding->body,parameters,feature,error,8000,scriptPath)) return false;
    JsonDocument output,value;
    if(deserializeJson(value,feature)) { error="Feature returned invalid JSON";return false; }
    output["status"]="completed";output["action"]=action;output["tool"]=tool;
    output["result"]=value;output["hardware_verified"]=false;
    serializeJson(output,result);return true;
}
}

void mcpAppsBindUiTask() {
    uiTask=xTaskGetCurrentTaskHandle();
    mcpAppLifecycleEnableOwnershipTracking();
}

void mcpAppsPoll() {
    if(!uiTask || xTaskGetCurrentTaskHandle()!=uiTask || processing) return;
    if(!lockJob()) return;
    if(job.state!=APP_JOB_PENDING) { xSemaphoreGive(jobMutex);return; }
    job.state=APP_JOB_RUNNING;
    uint32_t id=job.id;
    String tool=job.tool,action=job.action,parameters=job.parameters;
    xSemaphoreGive(jobMutex);
    processing=true;
    String result,error;
    bool ok=execute(tool,action,parameters,result,error);
    processing=false;
    if(lockJob()) {
        if(job.id==id && job.state==APP_JOB_RUNNING) {
            job.ok=ok;job.result=result;job.error=error;job.state=APP_JOB_DONE;
        }
        xSemaphoreGive(jobMutex);
    }
    Mcp::event(ok ? "app-complete" : "app-failed",tool+"/"+action);
}

size_t mcpAppsCount() { return kMcpAppCount; }
bool mcpAppsIsTool(const String &name) { return findApp(name)!=nullptr; }
void mcpAppsAppendTool(JsonArray tools,size_t index) {
    if(index>=kMcpAppCount) return;
    const auto &app=kMcpApps[index];
    JsonObject item=tools.add<JsonObject>();
    item["name"]=app.name;item["description"]=app.description;
    JsonDocument schema;deserializeJson(schema,app.schema);item["inputSchema"]=schema;
}

String mcpAppsCall(const String &name,JsonDocument &arguments) {
    const auto *app=findApp(name);
    if(!app) return mcpTextResult("Unknown app tool",true);
    if(!arguments.is<JsonObject>()) return mcpTextResult("Expected object arguments",true);
    for(JsonPair pair:arguments.as<JsonObject>()) {
        String key=pair.key().c_str();
        if(key!="action" && key!="parameters") return mcpTextResult("Unknown app argument",true);
    }
    if(!arguments["action"].is<const char *>()) return mcpTextResult("Missing string action",true);
    String action=arguments["action"].as<String>();
    if(action=="describe") {
        if(!arguments["parameters"].isNull() && (!arguments["parameters"].is<JsonObject>() || arguments["parameters"].size()))
            return mcpTextResult("Describe accepts no parameters",true);
        return mcpTextResult(app->metadata,false);
    }
    JsonDocument params;
    if(arguments["parameters"].isUnbound()) params.to<JsonObject>();
    else params.set(arguments["parameters"]);
    if(!params.is<JsonObject>()) return mcpTextResult("Expected object parameters",true);
    if(action=="job_status") {
        if(params.size()!=1 || !params["job_id"].is<uint32_t>()) return mcpTextResult("Expected only integer job_id",true);
        if(!lockJob()) return mcpTextResult("App job manager busy",true);
        uint32_t id=params["job_id"].as<uint32_t>();
        if(job.id!=id || job.tool!=name || job.state==APP_JOB_IDLE) { xSemaphoreGive(jobMutex);return mcpTextResult("No matching retained app job",true); }
        if(job.state==APP_JOB_DONE) {
            bool ok=job.ok;String result=job.result,error=job.error;job.state=APP_JOB_IDLE;
            job.result="";job.error="";job.parameters="";
            xSemaphoreGive(jobMutex);return packResult(ok,result,error);
        }
        const char *state=job.state==APP_JOB_PENDING ? "pending":"running";
        xSemaphoreGive(jobMutex);return statusResult(state,id);
    }
    const auto *binding=findAction(name,action);
    if(!binding) return mcpTextResult("Action not implemented for this app; use describe",true);
    JsonDocument schema;String validationError;
    if(deserializeJson(schema,binding->schema) || !mcpValidateArguments(params.as<JsonVariantConst>(),schema.as<JsonObjectConst>(),validationError))
        return mcpTextResult(validationError.length() ? validationError : "Invalid compiled schema",true);
    String parameters;serializeJson(params,parameters);
    if(parameters.length()>8192) return mcpTextResult("App parameters exceed 8192-byte limit",true);
    if(!uiTask) return mcpTextResult("App UI dispatcher is not initialized",true);
    if(!lockJob()) return mcpTextResult("App job manager busy",true);
    if(job.state!=APP_JOB_IDLE) { xSemaphoreGive(jobMutex);return mcpTextResult("Another app job is pending, running, or awaiting collection",true); }
    ++job.id;if(!job.id) ++job.id;
    uint32_t id=job.id;
    job.tool=name;job.action=action;job.parameters=parameters;job.result="";job.error="";job.state=APP_JOB_PENDING;
    xSemaphoreGive(jobMutex);
    if(xTaskGetCurrentTaskHandle()==uiTask) mcpAppsPoll();
    uint32_t start=millis();
    while(millis()-start<15000) {
        if(lockJob()) {
            if(job.id==id && job.state==APP_JOB_DONE) {
                bool ok=job.ok;String result=job.result,error=job.error;job.state=APP_JOB_IDLE;
                job.result="";job.error="";job.parameters="";
                xSemaphoreGive(jobMutex);return packResult(ok,result,error);
            }
            xSemaphoreGive(jobMutex);
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    if(lockJob()) {
        if(job.id==id && job.state==APP_JOB_PENDING) {
            job.state=APP_JOB_IDLE;job.parameters="";xSemaphoreGive(jobMutex);
            return mcpTextResult("App UI dispatch timed out before execution; request cancelled",true);
        }
        xSemaphoreGive(jobMutex);
    }
    // Never replay an operation that may already have executed. Poll this ID.
    return statusResult("in_progress_poll_job_status",id);
}
