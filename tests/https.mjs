// Run in a disposable Fedora container. Pass an RPM fixture and the prepare executable.
import assert from 'node:assert/strict';
import { execFile, execFileSync } from 'node:child_process';
import { createHash } from 'node:crypto';
import { existsSync, mkdtempSync, readFileSync, readlinkSync, rmSync, writeFileSync, utimesSync, mkdirSync, copyFileSync } from 'node:fs';
import { createServer } from 'node:https';
import { promisify } from 'node:util';

assert(existsSync('/run/.containerenv'), 'Use a disposable Podman container');
const [fixture, prepare] = process.argv.slice(2);
const rpm = readFileSync(fixture);
const tmp = mkdtempSync('/tmp/rpmbridge-');
const anchor = '/etc/pki/ca-trust/source/anchors/' + tmp.split('/').pop() + '.crt';
const sha = data => createHash('sha256').update(data).digest('hex');
const cache = tmp + '/cache';
let scenario = 'valid', manifestRequests = 0, conditional = 0, full = 0, ranges = 0;
let url, server;
const waiting = [];
const files = [];
try {
    execFileSync('openssl', ['req','-x509','-newkey','rsa:2048','-nodes','-days','1',
        '-subj','/CN=localhost','-addext','subjectAltName=IP:127.0.0.1',
        '-keyout',tmp+'/key','-out',tmp+'/cert'], {stdio:'ignore'});
    copyFileSync(tmp+'/cert', anchor);
    execFileSync('update-ca-trust', ['extract']);
    server = createServer({cert:readFileSync(anchor),key:readFileSync(tmp+'/key')}, (req,res) => {
        if(req.url.startsWith('/parallel-')) {
            waiting.push(res);
            if(waiting.length===2) for(const reply of waiting)
                reply.end(JSON.stringify([{link:'/test.rpm',digest:sha(rpm),size:rpm.length}]));
            return;
        }
        if(req.url === '/manifest') {
            manifestRequests++;
            if(scenario === 'valid' && req.headers['if-none-match'] === '"release"') {
                conditional++;
                return res.writeHead(304).end();
            }
            const digest = scenario === 'valid' ? sha(rpm) : sha(scenario);
            return res.writeHead(200,{ETag:'"'+(scenario==='valid'?'release':scenario)+'"'}).end(
                JSON.stringify([{link:'/test.rpm',digest,size:rpm.length}]));
        }
        assert.equal(req.url,'/test.rpm');
        if(!req.headers.range) {
            full++;
            return res.writeHead(200).end(rpm);
        }
        ranges++;
        const [,start,end] = /^bytes=(\d+)-(\d+)$/.exec(req.headers.range).map(Number);
        assert(end < rpm.length-1);
        if(scenario==='ignored')return res.writeHead(200).end(rpm);
        const total = scenario==='changed' ? rpm.length+1 : rpm.length;
        res.writeHead(206,{'Content-Range':'bytes '+start+'-'+end+'/'+total});
        if(scenario==='disconnect')return res.destroy();
        if(scenario==='bad-magic')return res.end(Buffer.alloc(end-start+1));
        res.end(rpm.subarray(start,scenario==='short'?end:end+1));
    });
    await new Promise(resolve=>server.listen(0,'127.0.0.1',resolve));
    url = 'https://127.0.0.1:'+server.address().port;
    const cfg = `[source]
provider="json"
url="${url}/manifest"
items="$[*]"
link="$.link"
digest="$.digest"
size_path="$.size"
`;
    const key=sha(cfg), link=cache+'/'+key+'.current';
    writeFileSync(tmp+'/source.toml',cfg);
    const run = mode=>promisify(execFile)(prepare,[tmp+'/source.toml',cache,mode,key],{timeout:15000});
    await Promise.all([run('normal'),run('normal')]);
    assert.equal(manifestRequests,1);
    assert.equal(ranges,3);
    const generation=readlinkSync(link);
    const retired=cache+'/repo-retired';
    mkdirSync(retired);
    utimesSync(retired,1,1);
    utimesSync(generation,1,1);
    await run('refresh');
    assert.equal(conditional,1);
    assert.equal(ranges,3);
    assert(!existsSync(retired));
    assert(existsSync(generation+'/repodata/repomd.xml'));
    for(scenario of ['ignored','changed','short','disconnect','bad-magic']) {
        await assert.rejects(run('refresh'));
        assert.equal(readlinkSync(link),generation);
        const before=manifestRequests;
        await run('offline');
        assert.equal(manifestRequests,before);
    }
    scenario='valid';
    await run('refresh');
    assert.equal(conditional,2);
    assert.equal(full,0);
    if(process.argv.includes('--dnf')){
        const names=['a','b'].map(suffix=>'fixture-'+process.pid+'-'+suffix);
        for(const name of names){
            const path='/etc/dnf/external-rpm.d/'+name+'.toml';
            writeFileSync(path,cfg.replace('/manifest','/parallel-'+name),{flag:'wx'});
            files.push(path);
        }
        // Neither request receives a response until the other reaches the server.
        await promisify(execFile)('dnf',[...names.map(n=>'--repo=external-'+n),'repoquery'],{timeout:15000});
        assert.equal(waiting.length,2);
    }
    console.log('HTTPS, conditional requests, concurrent refresh, cleanup and offline recovery passed');
} finally {
    for(const file of files)rmSync(file,{force:true});
    server?.close();
    rmSync(anchor,{force:true});
    execFileSync('update-ca-trust',['extract']);
    rmSync(tmp,{recursive:true,force:true});
}
