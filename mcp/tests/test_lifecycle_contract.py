"""Host source-contract checks; NOT a native compile/device execution test."""
from pathlib import Path
import unittest
ROOT=Path(__file__).resolve().parents[2]/"src/core"
S=(ROOT/'mcp_app_lifecycle.cpp').read_text()
H=(ROOT/'mcp_app_lifecycle.h').read_text()
class Contract(unittest.TestCase):
    def test_bounded_mutex(self):
        self.assertIn('xSemaphoreTake(mutex,pdMS_TO_TICKS(100))',S)
        self.assertIn('~Unlock(){ xSemaphoreGive(mutex); }',S)
    def test_no_full_config_snapshot_or_persistence(self):
        self.assertIn('BruceTheme previousTheme',S)
        self.assertNotIn('BruceConfig previous',S)
        self.assertNotIn('.saveFile(',S)
        self.assertNotIn('.toJson(',S)
    def test_fail_closed_identity(self):
        self.assertIn('pinned_file_digest_mismatch',S)
        self.assertIn('theme || !(args["attest_installed_variant"] | false)',S)
        self.assertIn('ambiguous_filesystems',S)
        self.assertIn('partial_installation',S)
    def test_owner_and_stop_hook(self):
        self.assertIn('ownedTask==interpreterTaskHandler',S)
        self.assertIn('owner!=id',S)
        self.assertIn('ownership_stop_hook_not_integrated',S)
        self.assertIn('MUST be called from stopInterpreterTask',H)
        self.assertNotIn('vTaskDelete(',S)
    def test_queue_truth(self):
        self.assertIn('"launch_queued"',S)
        self.assertIn('result["running"]=false',S)
        self.assertNotIn('score',S)
    def test_theme_guards(self):
        for guard in ['theme_json_invalid','theme_asset_missing','theme_asset_size_invalid','known_invalid_theme','screen_size_mismatch_or_unrecognized','device_incompatible','theme_apply_failed_rolled_back']:
            self.assertIn(guard,S)
    def test_physical_screen_and_prior_hashes(self):
        self.assertIn('String(tft.width())+"x"+String(tft.height())',S)
        self.assertNotIn('String(tftHeight)',S)
        self.assertIn('prior_theme_assets_changed_revert_refused',S)
        self.assertIn('theme_asset_not_pinned',S)
        self.assertIn('theme_apply_field_readback_failed',S)
        self.assertIn('theme_revert_readback_failed',S)
        self.assertIn('theme_numeric_range_invalid',S)
    def test_led_snapshot(self):
        for field in ['ledBright','ledColor','ledBlinkEnabled','ledEffect','ledEffectSpeed','ledEffectDirection']:
            self.assertGreaterEqual(S.count('bruceConfig.'+field),2)
if __name__=='__main__': unittest.main()
