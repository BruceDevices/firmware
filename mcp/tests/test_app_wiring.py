"""Source wiring contracts, distinct from runtime/hardware verification."""
from pathlib import Path
import unittest
ROOT=Path(__file__).resolve().parents[2]
class Wiring(unittest.TestCase):
    def test_native_tools_are_routed_and_paginated(self):
        text=(ROOT/'src/core/mcp.cpp').read_text()
        self.assertIn('mcpAppsCall(name, a)',text)
        self.assertIn('mcpAppsAppendTool',text)
        self.assertIn('nextCursor',text)
        self.assertIn('Invalid tool-list cursor',text)
    def test_ui_task_dispatch_and_stop_ownership_are_hooked(self):
        self.assertTrue((ROOT/'src/core/mcp_apps.cpp').is_file())
        main=(ROOT/'src/main.cpp').read_text();globals=(ROOT/'include/globals.h').read_text()
        self.assertIn('mcpAppsBindUiTask();',main)
        self.assertIn('mcpAppsPoll();',globals)
        code=(ROOT/'src/modules/bjs_interpreter/interpreter.cpp').read_text()
        hook=code.index('mcpAppLifecycleInterpreterStopped(interpreterTaskHandler)')
        self.assertLess(hook,code.index('interpreterTaskHandler = NULL;',code.index('static void stopInterpreterTask()')))
if __name__=='__main__':unittest.main()
