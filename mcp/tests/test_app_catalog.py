"""Source-pinned App Store inventory contracts; no device/radio access."""
import importlib.util
import json
from pathlib import Path
import unittest

ROOT=Path(__file__).resolve().parents[1]

class CatalogContracts(unittest.TestCase):
    def load_registry(self):
        p=ROOT/'apps'/'catalog.py'
        self.assertTrue(p.is_file(),'Dedicated app catalog implementation is missing')
        spec=importlib.util.spec_from_file_location('bruce_app_catalog',p)
        module=importlib.util.module_from_spec(spec);spec.loader.exec_module(module)
        return module

    def test_catalog_entry_identity_and_counts(self):
        module=self.load_registry()
        data=module.load_catalog()
        self.assertEqual(len(data),71)
        self.assertEqual(sum(x['category']=='Themes' for x in data),33)
        self.assertEqual(len({x['app_id'] for x in data}),len(data))
        self.assertTrue(all(len(x['tool_name'])<=64 for x in data))
        snakes=[x for x in data if x['name']=='Snake']
        self.assertEqual(len(snakes),3)
        self.assertEqual(len({x['tool_name'] for x in snakes}),3)

    def test_unimplemented_actions_are_not_advertised(self):
        module=self.load_registry()
        self.assertTrue(hasattr(module,'compile_registry'),'Dedicated app registry compiler is missing')
        entry=module.load_catalog()[0]
        review={'slug':entry['slug'],'actions':[{'action':'fake_feature','input_schema':{'type':'object','properties':{},'additionalProperties':False}}]}
        registry=module.compile_registry([entry],[review],[])
        self.assertEqual([x['action'] for x in registry[0]['actions']],['describe'])
        self.assertEqual(registry[0]['unimplemented_actions'][0]['action'],'fake_feature')

    def test_generated_native_interface_advertises_only_wired_features(self):
        module=self.load_registry()
        self.assertTrue(hasattr(module,'render_interface'),'Native app interface generator is missing')
        entry=module.load_catalog()[0]
        review={'slug':entry['slug'],'actions':[{'action':'play_cricket','input_schema':{'type':'object','properties':{},'additionalProperties':False}}]}
        adapter={'app_id':entry['app_id'],'action':'play_cricket','implemented':True,'body':'return {done:true};','schema':review['actions'][0]['input_schema']}
        registry=module.compile_registry([entry],[review],[adapter])
        tools,header=module.render_interface(registry)
        self.assertEqual(len(tools),1)
        branches=tools[0]['inputSchema']['oneOf']
        self.assertEqual([x['properties']['action']['enum'][0] for x in branches],['describe','play_cricket'])
        self.assertNotIn('return {done:true};',header)
        manifest=module.runtime_manifest(registry[0],tools[0])
        self.assertEqual(manifest['actions'][1]['body'],'return {done:true};')
        self.assertIn('sha256',header)
        self.assertEqual((tools,header),module.render_interface(registry))

if __name__=='__main__':unittest.main()
