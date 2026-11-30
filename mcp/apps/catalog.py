"""Pinned upstream inventory, stable identities and compatibility metadata.

Inventory membership is not installation, compatibility or feature-test proof.
No network requests or device operations occur when importing this module.
"""
from __future__ import annotations
import hashlib
import json
from pathlib import Path
import re

CATALOG_PATH=Path(__file__).with_name('catalog.snapshot.json')

def stable_app_id(slug: str) -> str:
    normalized=re.sub('[^a-z0-9]+','_',slug.lower()).strip('_')
    return normalized[:43]+'_'+hashlib.sha256(slug.encode('utf-8')).hexdigest()[:8]

def load_catalog(path: str | Path = CATALOG_PATH) -> list[dict]:
    document=json.loads(Path(path).read_text(encoding='utf-8'))
    entries=[]
    seen=set()
    categories=document['categories']
    if len(categories)!=document['totalCategories']:
        raise ValueError('Upstream category total mismatch')
    for category in categories:
        apps=category['apps']
        if len(apps)!=category['count']:
            raise ValueError('Upstream category entry count mismatch')
        for app in apps:
            slug=app['slug']
            if slug in seen:
                raise ValueError('Duplicate upstream app slug')
            seen.add(slug)
            identity=stable_app_id(slug)
            entries.append(dict(app,app_id=identity,tool_name='bruce_app_'+identity,
                                skill_name='bruce-app-'+identity.replace('_','-'),
                                catalog_generated=document['generatedISO'],
                                implementation_status='inventory_only'))
    if len(entries)!=document['totalApps']:
        raise ValueError('Upstream total entry count mismatch')
    return entries


def compile_registry(entries: list[dict], reviews: list[dict], adapters: list[dict]) -> list[dict]:
    """Advertise executable actions only; retain blocked proposals separately.

    Child/source audit reports are not execution proof. A feature needs an
    explicit adapter body and implementation flag before it enters the schema.
    Hardware verification remains separate even after host contract tests pass.
    """
    by_slug={r['slug']:r for r in reviews}
    by_action={(a['app_id'],a['action']):a for a in adapters}
    out=[]
    for entry in entries:
        review=by_slug.get(entry['slug'],{})
        live=[{'action':'describe','schema':{'type':'object','properties':{},'additionalProperties':False},'kind':'describe'}]
        blocked=[]
        for action in review.get('actions',[]):
            adapter=by_action.get((entry['app_id'],action['action']))
            if adapter and adapter.get('implemented') is True and adapter.get('body'):
                live.append(dict(adapter,kind='feature',schema=adapter.get('schema',action['input_schema'])))
            else:
                blocked.append({'action':action['action'],'reason':(adapter or {}).get('blocker','No executable adapter implemented')})
        item=dict(entry,actions=live,unimplemented_actions=blocked,review=review,
                  hardware_verified=False,implementation_status='partial' if blocked else 'host_implementation')
        out.append(item)
    return out


def pack_manifest(value: dict) -> bytes:
    return json.dumps(value,ensure_ascii=True,sort_keys=True,separators=(',',':')).encode()

def runtime_manifest(app: dict, tool: dict) -> dict:
    review=app.get('review',{})
    meta={k:app.get(k) for k in ('app_id','slug','name','category','version','commit','unimplemented_actions','hardware_verified')}
    meta['compatibility']=review.get('compatibility',{'supported_devices':app.get('supported-devices'),'screen_size':app.get('supported-screen-size')})
    meta['source_review_status']=review.get('status',review.get('implementation_status','not_reviewed'))
    meta.update(app.get('runtime_metadata',{}))
    if 'files' not in meta:
        files=[]
        for file in app.get('files',[]):
            source,dest=(file,file) if isinstance(file,str) else (file['source'],file['destination'])
            directory=('/Themes/'+app['name'] if app['category']=='Themes' else '/BruceJS/'+app['category'])
            files.append({'install_path':directory+'/'+dest})
        meta['files']=files
    meta['files']=[{k:f[k] for k in ('install_path','sha256') if k in f} for f in meta['files']]
    actions=[{k:a[k] for k in ('action','kind','schema','body') if k in a} for a in app['actions']]
    return {'tool':tool,'metadata':meta,'actions':actions}

def render_interface(registry: list[dict]) -> tuple[list[dict],str]:
    """Embed immutable identities/digests; keep bulky resources outside app flash.

    Only these exact digest-authenticated manifests may supply feature bodies.
    This avoids touching the user's filesystem partition boundary.
    """
    tools=[];rows=[]
    for app in registry:
        branches=[]
        for action in app['actions']:
            branches.append({'type':'object','properties':{'action':{'type':'string','enum':[action['action']]},'parameters':action['schema']},'required':['action'],'additionalProperties':False})
        tool={'name':app['tool_name'],'description':app['name']+' — '+app['category']+'. Dedicated actions; describe lists prerequisites and blocked features.','inputSchema':{'oneOf':branches,'type':'object'}}
        tools.append(tool)
        digest=hashlib.sha256(pack_manifest(runtime_manifest(app,tool))).hexdigest()
        values=(app['tool_name'],'/mcp/apps/'+app['app_id']+'.json',digest)
        rows.append('    {'+', '.join(json.dumps(x) for x in values)+'}')
    header='// Generated offline. Resource sha256 values are trusted firmware pins.\n#pragma once\n#include <cstddef>\nstruct McpAppDescriptor { const char *name; const char *path; const char *sha256; };\nstatic const McpAppDescriptor kMcpApps[] = {\n'+',\n'.join(rows or ['    {nullptr,nullptr,nullptr}'])+'\n};\nstatic const size_t kMcpAppCount = '+str(len(rows))+';\n'
    return tools,header
