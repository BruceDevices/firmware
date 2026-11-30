"""Execute adapters with the real pinned MicroQuickJS engine, not Node."""
from pathlib import Path
import json,os,subprocess,tempfile,unittest
ROOT=Path(__file__).resolve().parents[2]
ENGINE=Path(os.environ.get('MQJS_BIN','/root/.hermes/cache/scratch/bruce-mquickjs-host/mqjs'))
ADAPTERS=json.loads((ROOT/'mcp/apps/feature-adapters.json').read_text())['adapters']
@unittest.skipUnless(ENGINE.is_file(),'Build pinned MicroQuickJS and set MQJS_BIN')
class MicroQuickJsFeatures(unittest.TestCase):
    def run_body(self,adapter,args,prefix=''):
        program=prefix+'\nprint(JSON.stringify((function(args){'+adapter['body']+'})('+json.dumps(args)+')));'
        with tempfile.TemporaryDirectory() as tmp:
            file=Path(tmp)/'test.js';file.write_text(program)
            result=subprocess.run([str(ENGINE),str(file)],capture_output=True,text=True,timeout=3)
            if result.returncode:raise ValueError(result.stderr or result.stdout)
            return json.loads(result.stdout)
    def test_all_implemented_adapter_syntax_and_extra_argument_rejection(self):
        for adapter in ADAPTERS:
            if not adapter['implemented']:continue
            with self.subTest(app=adapter['app_id'],action=adapter['action']):
                with tempfile.TemporaryDirectory() as tmp:
                    file=Path(tmp)/'syntax.js';file.write_text('(function(args){'+adapter['body']+'});print("parsed");')
                    result=subprocess.run([str(ENGINE),str(file)],capture_output=True,text=True,timeout=3)
                    self.assertEqual(result.returncode,0,result.stderr)
                    self.assertEqual(result.stdout.strip(),'parsed')
                with self.assertRaises(ValueError):self.run_body(adapter,{'__unknown':True})
    def test_calculators_known_vectors_and_errors(self):
        for adapter in [a for a in ADAPTERS if a['action']=='calculate']:
            for operator,right,want in [('+',3,10),('-',3,4),('*',3,21),('/',2,3.5)]:
                with self.subTest(app=adapter['app_id'],operator=operator):self.assertEqual(self.run_body(adapter,{'left':7,'operator':operator,'right':right})['result'],want)
            with self.assertRaises(ValueError):self.run_body(adapter,{'left':1,'operator':'/','right':0})
            with self.assertRaises(ValueError):self.run_body(adapter,{'left':'1+1','operator':'+','right':1})
    def test_ean_vector_and_morse(self):
        ean=next(a for a in ADAPTERS if a['action']=='build_ean13')
        out=self.run_body(ean,{'digits':'400638133393'});self.assertEqual(out['code'],'4006381333931');self.assertEqual(len(out['pattern']),95)
        with self.assertRaises(ValueError):self.run_body(ean,{'digits':'abcdefghijkl'})
        morse=next(a for a in ADAPTERS if a['action']=='lookup_grid_symbol')
        for symbol,expected in [('A','.-'),('Z','--..'),('0',None)]:self.assertEqual(self.run_body(morse,{'symbol':symbol})['morse'],expected)
    def test_explicit_audio_boundary_fake(self):
        prefix="var calls=[];function require(name){if(name!=='audio')throw Error('unexpected module');return {tone:function(f,d,a){calls.push([f,d,a]);}};}"
        adapter=next(a for a in ADAPTERS if a['action']=='play_note')
        out=self.run_body(adapter,{'note':'A4','duration_ms':200},prefix)
        self.assertFalse(out['hardware_verified'])
        adapter=next(a for a in ADAPTERS if a['action']=='play_digits')
        out=self.run_body(adapter,{'digits':'1#'},prefix)
        self.assertEqual(out['tone_calls'],4);self.assertEqual(out['mode'],'sequential_not_simultaneous')
if __name__=='__main__':unittest.main()
