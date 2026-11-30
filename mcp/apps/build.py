"""Offline, reproducible native registry and distributable skill generation."""
from pathlib import Path
import argparse,json,zipfile
from catalog import load_catalog,compile_registry,render_interface,runtime_manifest,pack_manifest
HERE=Path(__file__).resolve().parent
ROOT=HERE.parents[1]
def packed(value):return json.dumps(value,indent=2,ensure_ascii=False)+'\n'
def build():
    entries=load_catalog()
    reviews=json.loads((HERE/'source-review.json').read_text())
    adapters=json.loads((HERE/'feature-adapters.json').read_text())['adapters']
    assets=json.loads((HERE/'asset-hashes.json').read_text())
    lifecycle_path=HERE/'lifecycle-actions.json'
    lifecycle=json.loads(lifecycle_path.read_text()) if lifecycle_path.exists() else {}
    registry=compile_registry(entries,reviews,adapters)
    by_slug={e['slug']:e for e in reviews}
    for app in registry:
        review=by_slug[app['slug']]
        files=[f for f in assets if f['slug']==app['slug']]
        app['runtime_metadata']={'files':files,'compatibility':review.get('compatibility',{'supported_devices':app.get('supported-devices'),'screen_size':app.get('supported-screen-size')}),'controls':review.get('controls'),'ui_keys':lifecycle.get(app['app_id'],{}).get('ui_keys',[])}
        app['runtime_metadata'].update({k:v for k,v in lifecycle.get(app['app_id'],{}).items() if k!='actions'})
        for action in lifecycle.get(app['app_id'],{}).get('actions',[]):app['actions'].append(action)
        if len(app['actions'])>1:
            app['actions'].append({'action':'job_status','kind':'status','schema':{'type':'object','properties':{'job_id':{'type':'integer','minimum':1}},'required':['job_id'],'additionalProperties':False}})
        if any(f.get('error') for f in files):app['runtime_metadata']['blocked_reason']='Pinned upstream asset unavailable'
        if app['name']=='Mad Shark':app['runtime_metadata']['blocked_reason']='Pinned theme JSON malformed; referenced wifi.gif absent'
        app['runtime_metadata']['provenance']=review.get('provenance',review.get('source',{}))
    tools,header=render_interface(registry)
    (ROOT/'include/mcp_app_registry.generated.h').write_text(header)
    (HERE/'tools.generated.json').write_text(packed({'hardware_verified':False,'tools':tools}))
    package_root=ROOT/'mcp/skills/apps';package_root.mkdir(parents=True,exist_ok=True)
    for app,tool in zip(registry,tools):
        directory=package_root/app['skill_name'];directory.mkdir(exist_ok=True)
        manifest={'app_id':app['app_id'],'slug':app['slug'],'name':app['name'],'commit':app['commit'],'tool':tool,'hardware_verified':False,'firmware_compilation':'see release verification report','blocked_actions':app['unimplemented_actions'],'requirements':app.get('runtime_metadata'),'source_review':by_slug[app['slug']]}
        (directory/'manifest.json').write_text(packed(manifest))
        live=[a['action'] for a in app['actions']]
        text='---\nname: '+app['skill_name']+'\ndescription: Use when controlling this exact Bruce App Store variant.\n---\n# '+app['name']+'\n\nIdentity: `'+app['slug']+'`\n\nDedicated tool: `'+app['tool_name']+'`.\n\nRead `manifest.json` for the exact action schemas, source anchors, hardware prerequisites and blocked actions. Call `describe` before using a feature.\n\nAvailable action names: '+', '.join('`'+x+'`' for x in live)+'.\n\nArguments use `{ "action": "NAME", "parameters": { ... } }`. Never send JavaScript, guess unavailable parameters, or substitute launch for feature completion.\n\nNative implementation and host contracts are not hardware proof. Queued launch/key/stop statuses do not prove UI consumption or completion. Poll `job_status` only when a call returns a job ID. Do not replay operations with uncertain completion.\n\nRequire explicit scope/confirmation for writes and bounded radio operations. Preserve other applications, credentials and files. Unknown device metadata does not establish compatibility; duplicate names do not establish installed-file identity. Themes require exact dimensions and verified assets; revert is session-local, not a persisted configuration restore.\n'
        if app['unimplemented_actions']:text+='\nBlocked/unimplemented features: '+', '.join('`'+a['action']+'`' for a in app['unimplemented_actions'])+'. Never claim these are available.\n'
        (directory/'SKILL.md').write_text(text)
    package_dirs=sorted(p for p in package_root.iterdir() if p.is_dir())
    expected={a['skill_name'] for a in registry}
    if {p.name for p in package_dirs}!=expected:raise ValueError('Unexpected or missing package directories')
    archive=ROOT/'mcp/bruce-app-skills.zip'
    with zipfile.ZipFile(archive,'w',compression=zipfile.ZIP_DEFLATED) as z:
        for directory in package_dirs:
            for file in sorted(directory.iterdir()):
                info=zipfile.ZipInfo(str(file.relative_to(package_root)),date_time=(1980,1,1,0,0,0));info.compress_type=zipfile.ZIP_DEFLATED
                z.writestr(info,file.read_bytes())
    summary={'apps':len(registry),'packages':len(package_dirs),'feature_actions':sum(a['kind']=='feature' for e in registry for a in e['actions']),'lifecycle_actions':sum(a['kind']=='lifecycle' for e in registry for a in e['actions']),'hardware_verified':False}
    (HERE/'build-summary.json').write_text(packed(summary));print(json.dumps(summary))
if __name__=='__main__':build()
