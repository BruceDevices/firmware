"""Compile the firmware's actual JSON helpers against real ArduinoJson."""
from pathlib import Path
import json
import os
import subprocess
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[2]

class JsonContracts(unittest.TestCase):
    def test_result_escapes_device_text(self):
        header=ROOT/'include/mcp_json.h'
        self.assertTrue(header.is_file(),'Safe MCP result serializer is missing')
        default='/mnt/signalflow/docker-data/volumes/bruce-firmware_pio_build/_data/libdeps/lilygo-t-deck/ArduinoJson/src'
        include=Path(os.environ.get('ARDUINOJSON_INCLUDE',default))
        self.assertTrue((include/'ArduinoJson.h').is_file(),'Set ARDUINOJSON_INCLUDE to the ArduinoJson src directory')
        with tempfile.TemporaryDirectory() as tmp:
            cpp=Path(tmp)/'test.cpp';exe=Path(tmp)/'test'
            cpp.write_text('#include <string>\n#include <iostream>\n#include <ArduinoJson.h>\nusing String=std::string;\n#include "mcp_json.h"\nint main(){std::cout<<mcpTextResult("quote \\\" slash \\\\ newline\\n tab\\t", false);}\n')
            subprocess.run(['g++','-std=c++17','-I'+str(include),'-I'+str(ROOT/'include'),str(cpp),'-o',str(exe)],check=True,capture_output=True,text=True)
            response=json.loads(subprocess.check_output([str(exe)],text=True))
            self.assertEqual(response['content'][0]['text'],'quote " slash \\ newline\n tab\t')
            self.assertIs(response['isError'],False)

if __name__=='__main__':unittest.main()
