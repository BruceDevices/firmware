"""Host-compile the exact native typed-argument validation code."""
from pathlib import Path
import os,subprocess,tempfile,unittest
ROOT=Path(__file__).resolve().parents[2]
class NativeSchemas(unittest.TestCase):
    def test_types_required_extra_fields_and_secret_safe_errors(self):
        self.assertTrue((ROOT/'include/mcp_schema.h').is_file(),'Native argument validator is missing')
        include=os.environ.get('ARDUINOJSON_INCLUDE','/mnt/signalflow/docker-data/volumes/bruce-firmware_pio_build/_data/libdeps/lilygo-t-deck/ArduinoJson/src')
        program=r'''#include <string>
#include <iostream>
#include <ArduinoJson.h>
using String=std::string;
#include "mcp_schema.h"
int main(){
 JsonDocument schema,value;String err;
 deserializeJson(schema,R"({"type":"object","properties":{"n":{"type":"integer","minimum":1,"maximum":4},"digits":{"type":"string","pattern":"^[0-9]{12}$"}},"required":["n"],"additionalProperties":false})");
 deserializeJson(value,R"({"n":2,"digits":"123456789012"})");
 if(!mcpValidateArguments(value.as<JsonVariantConst>(),schema.as<JsonObjectConst>(),err))return 1;
 for(const char *bad:{R"({"n":true})",R"({"n":1.5})",R"({"n":5})",R"({})",R"({"n":2,"secret":"DO_NOT_ECHO"})",R"({"n":2,"digits":"abcdefghijkl"})"}){
  deserializeJson(value,bad);err="";
  if(mcpValidateArguments(value.as<JsonVariantConst>(),schema.as<JsonObjectConst>(),err))return 2;
  if(err.empty()||err.find("DO_NOT_ECHO")!=String::npos)return 3;
 }
 std::cout<<"PASS";
}'''
        with tempfile.TemporaryDirectory() as tmp:
            source=Path(tmp)/'test.cpp';exe=Path(tmp)/'test';source.write_text(program)
            subprocess.run(['g++','-std=c++17','-I'+include,'-I'+str(ROOT/'include'),str(source),'-o',str(exe)],check=True,capture_output=True,text=True)
            self.assertEqual(subprocess.check_output([str(exe)],text=True),'PASS')
if __name__=='__main__':unittest.main()
