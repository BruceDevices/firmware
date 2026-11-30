from pathlib import Path
import contextlib,importlib.util,io,json,unittest
ROOT=Path(__file__).resolve().parents[2]
class SerialContracts(unittest.TestCase):
    def module(self):
        spec=importlib.util.spec_from_file_location('bruce_stdio',ROOT/'mcp/bruce-mcp-stdio.py')
        assert spec is not None and spec.loader is not None
        module=importlib.util.module_from_spec(spec);spec.loader.exec_module(module);return module
    def test_notifications_and_boot_logs_do_not_replace_correlated_reply(self):
        module=self.module()
        lines=[b'boot log\n',b'{"jsonrpc":"2.0","method":"notifications/message","params":{"level":"info","data":"done"}}\n',b'{"jsonrpc":"2.0","id":999,"result":{}}\n',b'{"jsonrpc":"2.0","id":"feature-1","result":{"ok":true}}\n']
        class Serial:
            timeout=1
            def reset_input_buffer(self):pass
            def write(self,payload):return len(payload)
            def readline(self):return lines.pop(0) if lines else b''
        transport=module.SerialTransport.__new__(module.SerialTransport);transport.ser=Serial()
        with contextlib.redirect_stdout(io.StringIO()) as stdout:result=transport.call({'jsonrpc':'2.0','id':'feature-1','method':'tools/call'})
        self.assertEqual(result['id'],'feature-1');self.assertTrue(result['result']['ok'])
        self.assertEqual(json.loads(stdout.getvalue())['method'],'notifications/message')
    def test_notification_does_not_wait_for_reply(self):
        module=self.module()
        class Serial:
            def reset_input_buffer(self):pass
            def write(self,payload):return len(payload)
            def readline(self):raise AssertionError('Notifications must not wait for a response')
        transport=module.SerialTransport.__new__(module.SerialTransport);transport.ser=Serial()
        self.assertIsNone(transport.call({'jsonrpc':'2.0','method':'notifications/initialized'}))
if __name__=='__main__':unittest.main()
