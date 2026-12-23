// Run in a disposable Fedora container. Pass an RPM fixture and the prepare executable.
import assert from 'node:assert/strict';
import {execFile, execFileSync} from 'node:child_process';
import {gzipSync, gunzipSync} from 'node:zlib';
import {createHash} from 'node:crypto';
import {
    existsSync,
    statfsSync,
    appendFileSync,
    mkdtempSync,
    readFileSync,
    readdirSync,
    symlinkSync,
    renameSync,
    statSync,
    chmodSync,
    chownSync,
    readlinkSync,
    rmSync,
    writeFileSync,
    utimesSync,
    mkdirSync,
    copyFileSync
} from 'node:fs';
import {createServer} from 'node:https';
import {createServer as createProxy} from 'node:http';
import {promisify} from 'node:util';

assert(existsSync('/run/.containerenv'), 'Use a disposable Podman container');
const [fixture, prepare] = process.argv.slice(2);
let rpm = readFileSync(fixture), other, otherDownloads = 0;
const tmp = mkdtempSync('/tmp/rpmbridge-');
const anchor = '/etc/pki/ca-trust/source/anchors/' + tmp.split('/').pop() + '.crt';
const sha = data => createHash('sha256').update(data).digest('hex');
const cache = tmp + '/cache';
let scenario = 'valid', manifestRequests = 0, conditional = 0, full = 0, ranges = 0;
let url, server, interrupt, requests = 0;
const waiting = [];
const targetRequests = [];
const files = [];
const versions = new Map();
try {
    execFileSync('openssl',
                 [
                     'req', '-x509', '-newkey', 'rsa:2048', '-nodes', '-days', '1', '-subj', '/CN=localhost',
                     '-addext', 'subjectAltName=IP:127.0.0.1,DNS:api.github.com,DNS:github.com', '-keyout', tmp + '/key', '-out', tmp + '/cert'
                 ],
                 {stdio : 'ignore'});
    copyFileSync(tmp + '/cert', anchor);
    execFileSync('update-ca-trust', [ 'extract' ]);
    server = createServer({cert : readFileSync(anchor), key : readFileSync(tmp + '/key')}, (req, res) => {
        requests++;
        if (req.headers.host === 'github.com') {
            assert.equal(req.headers.authorization, undefined);
            const html = name => readFileSync(new URL('./fixtures/api/github-' + name + '.html', import.meta.url), 'utf8');
            if (req.url === '/a/b/releases')
                return res.end(scenario === 'broken-layout' ? '<html></html>' : html('releases'));
            if (scenario === 'missing-fragment')
                return res.writeHead(404).end();
            if (req.url === '/a/b/releases/expanded_assets/v1')
                return res.end(html('assets').replace('a'.repeat(64), sha(rpm)));
            assert.equal(req.url, '/a/b/releases/download/v1/app.rpm');
            if (req.method === 'HEAD')
                return res.writeHead(200, {'Content-Length': rpm.length}).end();
            req.url = '/test.rpm';
        }
        if (req.headers.host === 'api.github.com') {
            assert.notEqual(scenario, 'html-only');
            assert.equal(req.headers.authorization, ['broken-layout', 'missing-fragment'].includes(scenario) ? undefined : 'Bearer github_pat_fixture');
            if (scenario === 'moved')
                return res.writeHead(302, {Location: url + '/manifest'}).end();
            if (req.url === '/repos/a/b')
                return res.end(JSON.stringify({archived: false}));
            assert.equal(req.url, '/repos/a/b/releases?per_page=30&page=1');
            const assets = [{name: 'app.rpm', browser_download_url: url + '/test.rpm',
                             digest: 'sha256:' + sha(rpm), size: rpm.length}];
            return res.end(JSON.stringify([{tag_name: 'v1', assets}]));
        }
        assert.equal(req.headers.authorization, undefined);
        if (req.url === '/forbidden')
            return res.writeHead(403).end();
        if (req.url === '/exhausted')
            return res.writeHead(403, {'X-RateLimit-Remaining': '0',
                                      'X-RateLimit-Reset': Math.floor(Date.now()/1000) + 600}).end();
        if (req.url.startsWith('/fc') && scenario === 'limited')
            return res.writeHead(429, {'Retry-After': 120}).end();
        if (/^\/fc[0-9]+\/\w+\/manifest$/.test(req.url)) {
            targetRequests.push(req.url);
            return res.end(JSON.stringify([ {link : '/test.rpm', digest : sha(rpm), size : rpm.length} ]));
        }
        if (req.url === '/oversized')
            return res.end(Buffer.alloc(8388609));
        if (req.url === '/redirect')
            return res.writeHead(302, {Location : '/manifest'}).end();
        if (req.url === '/downgrade')
            return res.writeHead(302, {Location : 'http://127.0.0.1:1/manifest'}).end();
        if (req.url === '/invalid-json')
            return res.end('<html>');
        if (req.url === '/unavailable')
            return res.writeHead(503).end();
        if (req.url === '/app.sha256')
            return res.end(sha(rpm) + '\n');
        if (req.url.startsWith('/parallel-')) {
            if (waiting.length === 2 || !/-[ae]$/.test(req.url))
                return res.end(JSON.stringify([ {link : '/test.rpm', digest : sha(rpm), size : rpm.length} ]));
            waiting.push(res);
            if (waiting.length === 2)
                for (const reply of waiting)
                    reply.end(JSON.stringify([ {link : '/test.rpm', digest : sha(rpm), size : rpm.length} ]));
            return;
        }
        if (req.url === '/api/v1/repos/history/app')
            return res.end(JSON.stringify({archived: false}));
        if (req.url.startsWith('/api/v1/repos/history/app/releases?')) {
            const releases = Array.from(versions, ([name, data]) => ({
                tag_name: 'v' + name.at(-5),
                assets: [{name, size: data.length, digest: 'sha256:' + sha(data),
                          browser_download_url: url + '/' + name}]
            }));
            return res.end(JSON.stringify(releases));
        }
        if (req.url === '/api/v1/repos/a/b')
            return res.end(JSON.stringify({archived : scenario === 'renamed'}));
        if (req.url.startsWith('/api/v1/repos/a/b/releases?')) {
            const assets =
                [ 'app', 'extra' ].map(name => ({
                                           name : name + '-1.0.x86_64.rpm',
                                           browser_download_url : url + '/test.rpm',
                                           digest : scenario === 'valid' ? 'sha256:' + sha(rpm) : undefined,
                                           size : rpm.length
                                       }));
            if (scenario === 'sidecar' || scenario === 'ambiguous')
                assets.push({name : 'app-1.0.x86_64.rpm.sha256', browser_download_url : url + '/app.sha256'});
            if (scenario === 'sidecar' || scenario === 'ambiguous' || scenario === 'valid')
                assets.push({name : 'SHA256SUMS', browser_download_url : url + '/unavailable'});
            if (scenario === 'ambiguous')
                assets.push(
                    {name : 'app-1.0.x86_64.rpm.sha256sum', browser_download_url : url + '/unavailable'});
            const releases = [ {tag_name : 'desktop-v1.0', assets, published_at : '2020-01-01T00:00:00Z'} ];
            if (scenario === 'delay') {
                for (const item of assets)
                    item.digest = 'sha256:' + sha(rpm);
                releases.unshift({tag_name : 'desktop-v2.0', assets, published_at : new Date().toISOString()});
            }
            if (['renamed', 'tag', 'multiple', 'gone'].includes(scenario)) {
                for (const item of assets)
                    item.digest = 'sha256:' + sha(rpm);
                const next = [ {...assets[0], name : 'new-2.0.x86_64.rpm'} ];
                if (scenario === 'multiple')
                    next.push(assets[1]);
                if (scenario === 'gone')
                    releases.pop();
                releases.unshift(scenario === 'tag' ? {tag_name : 'new-v2.0', assets}
                                                     : {tag_name : 'desktop-v2.0', assets : next});
            }
            return res.end(JSON.stringify(releases));
        }
        if (req.url === '/manifest') {
            manifestRequests++;
            if (interrupt) {
                interrupt.kill('SIGKILL');
                interrupt = undefined;
                return res.destroy();
            }
            if (scenario === 'valid' && req.headers['if-none-match'] === '"release"') {
                conditional++;
                return res.writeHead(304).end();
            }
            const digest = ['valid', 'fallback', 'substitute'].includes(scenario) ? sha(rpm) : sha(scenario);
            return res.writeHead(200, {ETag : '"' + (scenario === 'valid' ? 'release' : scenario) + '"'})
                .end(JSON.stringify([ {link : '/test.rpm', digest, size : rpm.length} ]));
        }
        if (req.url === '/other-manifest' || req.url === '/collision-manifest') {
            const link = req.url === '/other-manifest' ? '/other.rpm' : '/second/test.rpm';
            return res.end(JSON.stringify([{link, digest: sha(other), size: other.length}]));
        }
        const historical = versions.get(req.url.slice(1));
        assert(historical || ['/other.rpm', '/second/test.rpm', '/test.rpm'].includes(req.url));
        const artifact = historical ?? (req.url === '/test.rpm' ? rpm : other);
        if (!req.headers.range) {
            if (artifact === other) otherDownloads++;
            else full++;
            return res.writeHead(200).end(scenario === 'substitute' ? Buffer.alloc(artifact.length) : artifact);
        }
        ranges++;
        const [, start, end] = /^bytes=(\d+)-(\d+)$/.exec(req.headers.range).map(Number);
        assert(end < artifact.length - 1);
        if (scenario === 'ignored' || scenario === 'fallback')
            return res.writeHead(200).end(scenario === 'substitute' ? Buffer.alloc(artifact.length) : artifact);
        const total = scenario === 'changed' ? artifact.length + 1 : artifact.length;
        res.writeHead(206, {'Content-Range' : 'bytes ' + start + '-' + end + '/' + total});
        if (scenario === 'disconnect')
            return res.destroy();
        if (scenario === 'bad-magic')
            return res.end(Buffer.alloc(end - start + 1));
        res.end(artifact.subarray(start, scenario === 'short' ? end : end + 1));
    });
    await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
    url = 'https://127.0.0.1:' + server.address().port;
    const cfg = readFileSync(new URL("./fixtures/config/https.toml", import.meta.url), "utf8")
                    .replace("{origin}", url);
    if (process.argv.includes('--dnf')) {
        // Keep the entire test on loopback, including the authenticated API request.
        const token = '/etc/rpmbridge/github.token';
        writeFileSync(token, 'github_pat_fixture\n', {flag: 'wx', mode: 0o600});
        files.push(token);
        const proxy = createProxy();
        proxy.on('connect', (req, socket) => {
            assert(['api.github.com:443', 'github.com:443'].includes(req.url));
            socket.write('HTTP/1.1 200 OK\r\n\r\n');
            server.emit('connection', socket);
        });
        try {
            await new Promise(resolve => proxy.listen(0, '127.0.0.1', resolve));
            const env = {https_proxy: 'http://127.0.0.1:' + proxy.address().port, no_proxy: '127.0.0.1'};
            const source = new URL('./fixtures/config/github-html.toml', import.meta.url);
            const config = readFileSync(source, 'utf8') + 'asset = "app.rpm"\n';
            const path = tmp + '/authenticated.toml';
            writeFileSync(path, config);
            const attempt = () => promisify(execFile)(prepare, [path, tmp + '/auth', 'refresh', sha(config)], {env});
            await assert.rejects(attempt(), /root:rpmbridge/);
            execFileSync('chgrp', ['rpmbridge', token]);
            chmodSync(token, 0o640);
            assert.doesNotMatch((await attempt()).stderr, /anonymous GitHub REST API/);
            scenario = 'moved';
            await assert.rejects(attempt(), /repository moved/);
            rmSync(token);
            files.pop();
            scenario = 'html-only';
            assert.doesNotMatch((await attempt()).stderr, /anonymous GitHub REST API/);
            scenario = 'broken-layout';
            const fallback = await attempt();
            assert.equal(fallback.stderr.match(/anonymous GitHub REST API/g)?.length, 1);
            assert.match(fallback.stderr, /shared IP rate limit/);
            scenario = 'missing-fragment';
            assert.match((await attempt()).stderr, /shared IP rate limit/);
        } finally {
            proxy.close();
            scenario = 'valid';
            ranges = requests = 0;
        }
    }
    if (process.argv.includes('--benchmark')) {
        const measure = async (label, ...args) => {
            const start = performance.now(), before = requests;
            const {stderr} = await promisify(execFile)('/usr/bin/time',
                [ '-f', '%M KiB', 'dnf', ...args, '-q', 'repoquery' ], {timeout : 60000});
            console.log(label, Math.round(performance.now() - start), 'ms', requests - before,
                        'HTTP', stderr.trim().split('\n').at(-1));
        };
        await measure('baseline', '--disable-plugin=rpmbridge', '--disablerepo=*');
        await measure('empty', '--disablerepo=*');
        for (const count of [1, 10, 50]) {
            for (const file of files.splice(0)) rmSync(file);
            const repos = ['--repo=rpmbridge'];
            for (let i = 0; i < count; ++i) {
                const id = 'bench-' + process.pid + '-' + count + '-' + i;
                const path = '/etc/rpmbridge/sources.d/' + id + '.toml';
                writeFileSync(path, cfg, {flag : 'wx'});
                files.push(path);
            }
            await measure(count + ' cold', ...repos);
            const coldRequests = requests;
            for(let repeat = 0; repeat < 3; repeat++)
                await measure(count + ' warm', ...repos);
            assert.equal(requests, coldRequests);
            await measure(count + ' offline', '-C', ...repos);
            await measure(count + ' refresh', '--refresh', ...repos);
        }
        const outage = '/etc/rpmbridge/sources.d/bench-outage.toml';
        writeFileSync(outage, cfg.replace('/manifest', '/unavailable'), {flag : 'wx'});
        files.push(outage);
        await measure('outage', '--repo=rpmbridge');
        for (const file of files.splice(0))
            rmSync(file);
        manifestRequests = ranges = conditional = 0;
    }
    if (process.argv.includes('--signed')) {
        const bundle = process.argv[process.argv.indexOf('--signed') + 1];
        const path = '/etc/rpmbridge/sources.d/signed-fixture.toml';
        const pkg = 'rpmbridge-fixture';
        const transact = op => promisify(execFile)(
            'dnf', [ '-y', '--refresh', '--repo=rpmbridge', op, pkg ], {timeout : 30000});
        writeFileSync(path, cfg, {flag : 'wx'});
        files.push(path);
        rpm = readFileSync(bundle + '/rpmbridge-fixture-1.rpm');
        await assert.rejects(transact('install'), /key|signature/i);
        execFileSync('rpm', ['--import', bundle + '/key.asc']);
        await transact('install');
        const installed = () => readFileSync('/usr/share/rpmbridge-fixture/version', 'utf8').trim();
        assert.equal(installed(), '1');
        rpm = readFileSync(bundle + '/rpmbridge-fixture-2.rpm');
        scenario = 'substitute';
        await assert.rejects(transact('upgrade'), /checksum|digest/i);
        assert.equal(installed(), '1');
        scenario = 'valid';
        const approval = '/etc/rpmbridge/approvals.d/signed-fixture.toml';
        const saved = '/var/cache/rpmbridge/approved/signed-fixture.rpm';
        files.push(approval, saved);
        writeFileSync(path, cfg.replace('digest = "$.digest"', '') + '\n[trust]\nmissing_checksum = "manual"\n');
        await promisify(execFile)('dnf', ['-y', '--repo=rpmbridge', 'install', bundle + '/rpmbridge-other-1.rpm']);
        other = readFileSync(bundle + '/rpmbridge-other-2.rpm');
        const otherPath = '/etc/rpmbridge/sources.d/signed-other.toml';
        writeFileSync(otherPath, cfg.replace('/manifest', '/other-manifest'), {flag: 'wx'});
        files.push(otherPath);
        const mixed = () => promisify(execFile)('dnf', [
            '-y', '--repo=rpmbridge', 'upgrade', pkg, 'rpmbridge-other'
        ]);
        const approve = () => promisify(execFile)('bash', ['-ec',
            "printf 'y\\ny\\n' | dnf rpmbridge approve signed-fixture"]);
        full = 0;
        const pending = await promisify(execFile)('dnf', [
            '--repo=rpmbridge', '--setopt=optional_metadata_types=filelists',
            'repoquery', '--available', '--files', pkg
        ]);
        assert(pending.stdout.includes('/usr/share/rpmbridge-fixture/version'));
        await assert.rejects(mixed(), /rpmbridge approve signed-fixture/);
        assert.equal(installed(), '1');
        assert.equal(readFileSync('/usr/share/rpmbridge-other/version','utf8').trim(), '1');
        assert.equal(full, 0);
        await promisify(execFile)('dnf', ['--assumeno', 'rpmbridge', 'approve', 'signed-fixture']);
        await assert.rejects(promisify(execFile)('dnf', ['-y', 'rpmbridge', 'approve', 'signed-fixture']), /without -y/);
        assert.equal(full, 0);
        await approve();
        assert.equal(full, 1);
        assert.equal(sha(readFileSync(saved)), sha(rpm));
        const approved = readFileSync(approval, 'utf8');
        assert(approved.includes(sha(rpm)));
        const query = () => promisify(execFile)('dnf', ['--repo=rpmbridge', 'repoquery', '--available', pkg]);
        const result = await query();
        assert.match(result.stdout, /rpmbridge-fixture-(?:0:)?2-1\.noarch/, result.stderr);
        writeFileSync(approval, approved.replace('test.rpm', 'different.rpm'));
        await assert.rejects(mixed(), /rpmbridge approve signed-fixture/);
        writeFileSync(approval, approved);
        writeFileSync(otherPath, cfg.replace('/manifest', '/collision-manifest'));
        await assert.rejects(mixed(), /RPM download filename conflict/);
        writeFileSync(otherPath, cfg.replace('/manifest', '/other-manifest'));
        assert.equal(otherDownloads, 0);
        await mixed();
        assert.equal(otherDownloads, 1);
        assert.equal(full, 1);
        assert.equal(installed(), '2');
        assert.equal(readFileSync('/usr/share/rpmbridge-other/version','utf8').trim(), '2');
        await promisify(execFile)('dnf', ['-y', '--repo=rpmbridge', 'remove', 'rpmbridge-other']);
        console.log('Mixed transaction blocked, manually approved and reused exactly one full download');
        rmSync(otherPath);
        for (const version of [2, 1]) {
            const name = pkg + '-' + version + '.rpm';
            versions.set(name, readFileSync(bundle + '/' + name));
        }
        const history = readFileSync(new URL('./fixtures/config/history.toml', import.meta.url), 'utf8')
                            .replace('{origin}', url);
        writeFileSync(path, history);
        const dnf = (...args) => promisify(execFile)('dnf', ['-y', '--repo=rpmbridge', ...args], {timeout: 30000});
        const older = pkg + '-1-1.noarch';
        const beforeQuery = full;
        const available = (await dnf('repoquery', '--available', pkg)).stdout;
        assert.match(available, /fixture-(?:0:)?1-1/);
        assert.match(available, /fixture-(?:0:)?2-1/);
        assert((await dnf('-C', 'list', '--showduplicates', pkg)).stdout.includes('1-1'));
        assert.equal(full, beforeQuery);
        await dnf('downgrade', pkg);
        assert.equal(installed(), '1');
        await dnf('history', 'undo', 'last');
        assert.equal(installed(), '2');
        await dnf('downgrade', older);
        assert.equal(installed(), '1');
        await dnf('reinstall', pkg);
        assert.equal(installed(), '1');
        await dnf('distro-sync', pkg);
        assert.equal(installed(), '2');
        await dnf('remove', pkg);
        await dnf('install', older);
        assert.equal(installed(), '1');
        await dnf('upgrade', pkg);
        assert.equal(installed(), '2');
        await dnf('download', '--destdir=' + tmp, older);
        assert.equal(sha(readFileSync(tmp + '/' + pkg + '-1.rpm')), sha(versions.get(pkg + '-1.rpm')));
        writeFileSync(path, history + '\nrelease_limit = 1\n');
        assert.doesNotMatch((await query()).stdout, /fixture-(?:0:)?1-1/);
        await transact('remove');
        rmSync(path);
        console.log('Version queries, downgrade, history undo, reinstall, distro-sync, install and download passed');
        rpm = readFileSync(fixture);
        manifestRequests = ranges = full = conditional = 0;
        console.log('Signed install, rejected substitution, signed upgrade and removal passed');
    }
    const key = sha(cfg), link = cache + '/' + key + '.current';
    writeFileSync(tmp + '/source.toml', cfg);
    const run = mode =>
        promisify(execFile)(prepare, [ tmp + '/source.toml', cache, mode, key ], {timeout : 15000});
    const checkURL = endpoint => {
        const source = cfg.replace('/manifest', endpoint);
        const path = tmp + endpoint + '.toml';
        writeFileSync(path, source);
        return promisify(execFile)(prepare, [path, tmp + endpoint, 'refresh', sha(source)]);
    };
    await checkURL('/redirect');
    await assert.rejects(checkURL('/forbidden'), /HTTP 403 Forbidden/);
    await assert.rejects(checkURL('/exhausted'), /rate limit/);
    const retry = tmp + '/exhausted/' + sha(url) + '.retry';
    assert(statSync(retry).mtimeMs > Date.now() + 500000);
    const limitedRequests = requests;
    await assert.rejects(checkURL('/exhausted'), /rate limit/);
    assert.equal(requests, limitedRequests);
    utimesSync(retry, 1, 1);
    await assert.rejects(checkURL('/exhausted'), /rate limit/);
    assert.equal(requests, limitedRequests + 1);
    await assert.rejects(checkURL('/oversized'), /exceeds 8388608 bytes/);
    await assert.rejects(checkURL('/downgrade'), /protocol|unsupported/i);
    manifestRequests = ranges = 0;
    await Promise.all([ run('normal'), run('normal') ]);
    assert.equal(manifestRequests, 1);
    assert.equal(ranges, 3);
    const generation = readlinkSync(link);
    const http = cache + '/' + sha(url + '/manifest') + '.http';
    const compressed = readFileSync(http);
    const plain = gunzipSync(compressed);
    assert(plain.toString().startsWith('"release"\n'));
    writeFileSync(http, plain); // Simulate an existing uncompressed cache.
    const retired = cache + '/repo-retired';
    mkdirSync(retired);
    utimesSync(retired, 1, 1);
    utimesSync(generation, 1, 1);
    await run('refresh');
    assert.equal(conditional, 1);
    assert.equal(ranges, 3);
    assert(!existsSync(retired));
    assert(existsSync(generation + '/repodata/repomd.xml'));
    for (scenario of ['ignored', 'changed', 'short', 'disconnect', 'bad-magic']) {
        await assert.rejects(run('refresh'));
        assert.equal(readlinkSync(link), generation);
        const before = manifestRequests;
        await run('offline');
        assert.equal(manifestRequests, before);
    }
    scenario = 'valid';
    await run('refresh');
    assert.equal(conditional, 2);
    assert.deepEqual(gunzipSync(readFileSync(http)), plain);
    for (const damaged of [compressed.subarray(0, -5), gzipSync(Buffer.alloc(9 << 20))]) {
        writeFileSync(http, damaged);
        await run('refresh');
        assert.equal(conditional, 2);
        assert.deepEqual(gunzipSync(readFileSync(http)), plain);
    }
    const interrupted = run('refresh');
    interrupt = interrupted.child;
    await assert.rejects(interrupted, {signal : 'SIGKILL'});
    assert.equal(readlinkSync(link), generation);
    await run('offline');
    await run('refresh');
    assert(!readdirSync(cache).some(name => name.startsWith('tmp-')));
    if (process.argv.includes('--disk-full')) {
        const stats = statfsSync('/dev/shm');
        assert.equal(stats.type, 0x01021994, 'Expected a private tmpfs');
        assert(stats.blocks * stats.bsize <= 128 * 1024 * 1024, 'Use a small disposable container /dev/shm');
        const disk = mkdtempSync('/dev/shm/rpmbridge-');
        const fill = disk + '/filler';
        const pointer = disk + '/' + key + '.current';
        const attempt = mode => promisify(execFile)(prepare, [tmp + '/source.toml', disk, mode, key]);
        try {
            await attempt('normal');
            const before = readlinkSync(pointer);
            const block = Buffer.alloc(65536);
            assert.throws(() => {
                for (let i = 0; i <= stats.blocks * stats.bsize / block.length; i++)
                    appendFileSync(fill, block);
            }, {code : 'ENOSPC'});
            await assert.rejects(attempt('refresh'));
            assert.equal(readlinkSync(pointer), before);
            await attempt('offline');
            rmSync(fill);
            await attempt('refresh');
            await attempt('offline');
            console.log('Full tmpfs, offline reuse and recovery passed');
        } finally {
            rmSync(disk, {recursive : true, force : true});
        }
    }
    const header = cache + '/' + sha(rpm) + '.header';
    const original = readFileSync(header);
    writeFileSync(header, 'broken');
    const beforeRepair = ranges;
    await run('refresh');
    assert.equal(ranges, beforeRepair + 3);
    assert.deepEqual(readFileSync(header), original);
    writeFileSync(header, Buffer.concat([original, Buffer.from('extra')]));
    await run('refresh');
    assert.deepEqual(readFileSync(header), original);
    const index = readlinkSync(link) + '/repodata/repomd.xml';
    writeFileSync(index, readFileSync(index, 'utf8').replace('</repomd>', ''));
    await assert.rejects(run('offline'), /No cached metadata/);
    await run('normal');
    await run('offline');
    for (const suffix of ['repomd.xml', '-primary.xml.gz']) {
        const dir = readlinkSync(link) + '/repodata/';
        rmSync(dir + readdirSync(dir).find(name => name.endsWith(suffix)));
        await assert.rejects(run('offline'), /No cached metadata/);
        await run('normal');
        assert.notEqual(readlinkSync(link) + '/repodata/', dir);
        const repaired = readlinkSync(link);
        await run('refresh');
        assert.equal(readlinkSync(link), repaired);
        await run('offline');
    }
    assert.equal(full, 0);
    const fullConfig = cfg + '\n[metadata]\nallow_full_download = true\n';
    const fullPath = tmp + '/fallback.toml';
    writeFileSync(fullPath, fullConfig);
    const fallback = () => promisify(execFile)(prepare, [fullPath, tmp + '/fallback', 'refresh', sha(fullConfig)]);
    scenario = 'ignored';
    await assert.rejects(fallback(), /SHA-256 mismatch/);
    scenario = 'fallback';
    await fallback();
    assert.equal(full, 2);
    scenario = 'valid';
    full = 0;
    if (process.argv.includes('--worker-discovery')) {
        const dir = tmp + '/review';
        mkdirSync(dir);
        const worker = (...args) => promisify(execFile)(prepare, [...args, '--target', '45', 'x86_64']);
        scenario = 'no-digest';
        const manual = tmp + '/manual';
        mkdirSync(manual);
        await worker('--suggest', manual, url + '/a/b', 'forgejo', 'app-*.x86_64.rpm', '', '', '--signed');
        assert.match(readFileSync(manual + '/source.toml', 'utf8'), /missing_checksum = ['"]manual['"]/);
        assert.equal(full, 0);
        scenario = 'valid';
        await worker('--suggest', dir, url + '/a/b', 'forgejo', 'app-*.x86_64.rpm', '', '', '--signed');
        const source = dir + '/source.toml';
        const original = readFileSync(source, 'utf8');
        const sibling = tmp + '/sibling';
        const marker = sibling + '/marker';
        mkdirSync(sibling);
        writeFileSync(marker, 'unchanged');
        const result = await worker('--check', source);
        if (!result.stderr.includes('Landlock ABI 3 unavailable')) {
            const denied = tmp + '/denied';
            mkdirSync(denied);
            symlinkSync(marker, denied + '/source.toml');
            await assert.rejects(worker('--suggest', denied, url + '/a/b', 'forgejo',
                                        'app-*.x86_64.rpm', '', '', '--signed'));
            assert.equal(readFileSync(marker, 'utf8'), 'unchanged');
            console.log('Landlock denied writes through a symlink outside the workspace');
        }
        scenario = 'renamed';
        await worker('--inspect', source, dir + '/cache', dir + '/proposal');
        assert.equal(readFileSync(dir + '/proposal', 'utf8'), original.replace('app-*.', 'new-*.'));
        scenario = 'multiple';
        await worker('--inspect', source, dir + '/cache', dir + '/ambiguous');
        assert(!existsSync(dir + '/ambiguous'));
        scenario = 'valid';
    }
    if (process.argv.includes('--dnf')) {
        const command = (...args) =>
            promisify(execFile)('dnf', [ '-y', 'rpmbridge', ...args ], {timeout : 15000});
        const add = [ 'add', url + '/a/b', '--provider=forgejo' ];
        await assert.rejects(command(...add, '--dry-run'), /Multiple RPMs/);
        add.push('--asset=app-*.${basearch}.rpm');
        scenario = 'ambiguous';
        await assert.rejects(command(...add, '--dry-run'), /Multiple checksum files/);
        scenario = 'sidecar';
        await command(...add, '--dry-run');
        scenario = 'valid';
        const literal = 'app-*.rpm; echo unwanted';
        await assert.rejects(command(...add.slice(0, -1), '--asset=' + literal, '--dry-run'), /No RPM found/);
        const preview = await command(...add, '--dry-run');
        assert.match(preview.stdout, /desktop-v\*/);
        assert(preview.stdout.includes('app-*.${basearch}.rpm'));
        const id = preview.stderr.match(/Source ID: ([a-zA-Z0-9_-]+)/)[1];
        const path = '/etc/rpmbridge/sources.d/' + id + '.toml';
        assert(!existsSync(path) && !existsSync(path + '.disabled'));
        assert.doesNotMatch(preview.stdout, /allow_unsigned/);
        const unsigned = [...add, '--allow-unsigned' ];
        const consent = await command(...unsigned, '--dry-run');
        assert.match(consent.stdout, /allow_unsigned = true/);
        assert.match(consent.stderr, /future update/);
        await promisify(execFile)('dnf', [ '--assumeno', 'rpmbridge', ...unsigned ]);
        assert(!existsSync(path));
        assert.doesNotMatch(preview.stdout, /sudo dnf install/);
        const added = await command(...add);
        const packageName = execFileSync('rpm', [ '-qp', '--qf', '%{NAME}', fixture ], {encoding : 'utf8'});
        assert(added.stdout.includes('sudo dnf install ' + packageName + '\n'));
        files.push(path, path + '.disabled');
        assert.equal(readFileSync(path, 'utf8').trim(), preview.stdout.trim());
        await assert.rejects(command(...add), /already exists/);
        chmodSync(path, 0o600);
        await command('validate', id);
        await command('check', id);
        const repoId = 'rpmbridge';
        const runDnf = (...args) => promisify(execFile)('dnf', ['-q', '--repo=' + repoId, ...args]);
        const beforeList = requests;
        for (const args of [['repolist'], ['--refresh', 'repolist'], ['repo', 'list', '--all']]) {
            assert((await runDnf(...args)).stdout.includes(repoId));
        }
        await runDnf('repoquery', '--installed');
        assert.equal(requests, beforeList);
        assert((await runDnf('--refresh', 'repo', 'info')).stdout.includes(repoId));
        assert(requests > beforeList);
        const local = '/etc/rpmbridge/profiles.d/fixture' + process.pid + '.toml';
        const profile = readFileSync('/usr/share/rpmbridge/profiles/forgejo.toml', 'utf8');
        writeFileSync(local, profile, {flag : 'wx'});
        files.push(local);
        writeFileSync(path, preview.stdout.replace('forgejo', 'fixture' + process.pid));
        const repoQuery = (...args) => promisify(execFile)('dnf', [ ...args, '--repo=rpmbridge', 'repoquery' ]);
        await Promise.all([repoQuery(), repoQuery()]);
        await repoQuery('-C');
        writeFileSync(local, profile.replace('$.tag_name', '$.other_tag'));
        await assert.rejects(repoQuery('-C', '--setopt=skip_if_unavailable=false'), /No cached metadata/);
        writeFileSync(path, preview.stdout);
        await command('check', id);
        const work = '/var/cache/rpmbridge/work/rpmbridge-' + id;
        const uid = Number(execFileSync('id', ['-u', 'rpmbridge']));
        assert.notEqual(uid, 0);
        assert.equal(statSync(work).uid, uid);
        const status = readdirSync(work).filter(name => name.endsWith('.status')).map(name => work + '/' + name)
            .sort((a,b) => statSync(b).mtimeMs - statSync(a).mtimeMs)[0];
        assert.equal(statSync(status).uid, uid);
        assert.equal(statSync(path).uid, 0);
        renameSync(status, status + '.saved');
        try {
            symlinkSync(path, status);
            await assert.rejects(command('list'), /symbolic links/i);
        } finally {
            renameSync(status + '.saved', status);
        }
        chmodSync(path, 0o644);
        const listing = (await command('list')).stdout;
        assert.match(listing, /system cache/);
        assert(listing.includes(id + '\tenabled\trpmbridge\t'));
        const quiet = await promisify(execFile)('dnf', [ '--quiet', 'rpmbridge', 'list' ]);
        assert(!quiet.stdout.includes('system cache'));
        assert(preview.stdout.includes("package = '" + packageName + "'"));
        writeFileSync(path, preview.stdout.replace("package = '" + packageName + "'", "package = 'unexpected'"));
        await assert.rejects(command('check', id), /Expected package unexpected/);
        const mismatch = await promisify(execFile)('dnf', [ '--repo=rpmbridge', 'repoquery' ]);
        assert.match(mismatch.stderr, /Skipping unavailable source/);
        assert(!mismatch.stdout.includes(packageName));
        writeFileSync(path, preview.stdout);
        const saved = '# keep me\n' + readFileSync(path, 'utf8');
        writeFileSync(path, saved + '\n[trust]\nmin_release_age = "72h"\n');
        scenario = 'delay';
        assert.match((await command('check', id)).stderr, /Waiting for desktop-v2.0 until/);
        assert.match((await command('list')).stdout, /Waiting for desktop-v2.0 until/);
        writeFileSync(path, saved);
        scenario = 'renamed';
        const refreshed = await promisify(execFile)('dnf', [ '--refresh', '--repo=rpmbridge', 'repoquery' ]);
        assert.match(refreshed.stderr, /Archived, Asset mismatch: desktop-v2.0/);
        assert(refreshed.stdout.includes(packageName));
        const diagnosis = await command('check', id);
        assert.match(diagnosis.stderr, /Archived, Asset mismatch: desktop-v2.0/);
        assert.match(diagnosis.stderr, /Last match: desktop-v1.0/);
        assert.match((await command('list')).stdout, /Archived, Asset mismatch/);
        const repair = await command('repair', id, '--dry-run');
        assert(repair.stdout.includes(add.at(-1).slice(8).replace('app-', 'new-')));
        await promisify(execFile)('dnf', [ '--assumeno', 'rpmbridge', 'repair', id ]);
        assert.equal(readFileSync(path, 'utf8'), saved);
        scenario = 'multiple';
        await command('repair', id);
        assert.equal(readFileSync(path, 'utf8'), saved);
        scenario = 'tag';
        assert((await command('repair', id, '--dry-run')).stdout.includes('new-v*'));
        scenario = 'gone';
        await assert.rejects(command('check', id), /No matching RPMs/);
        await command('repair', id);
        assert.equal(readFileSync(path, 'utf8'), saved.replace('app-*.', 'new-*.'));
        await command('check', id);
        writeFileSync(path, saved);
        scenario = 'valid';
        await command('disable', id);
        assert((await command('list')).stdout.includes(id + '\tdisabled'));
        await command('enable', id);
        assert((await command('info', id)).stdout.includes('app-*.${basearch}.rpm'));
        writeFileSync(path, 'broken');
        await assert.rejects(command('validate', id));
        await command('disable', id);
        await assert.rejects(command('enable', id));
        await command('remove', id);
        assert(!existsSync(work));
        assert(!existsSync(path) && !existsSync(path + '.disabled'));
        assert.equal(full, 0);
        await command(...unsigned);
        assert.equal(readFileSync(path, 'utf8').trim(), consent.stdout.trim());
        scenario = 'missing';
        writeFileSync(path, consent.stdout + '\n[metadata]\nallow_full_download = true\n');
        await assert.rejects(command('check', id), /external SHA-256/);
        assert.equal(full, 0);
        scenario = 'valid';
        assert((await command('list')).stdout.includes(id + '\tenabled\trpmbridge-unsigned\t'));
        const secondPath = '/etc/rpmbridge/sources.d/signed-copy.toml';
        writeFileSync(secondPath, cfg, {flag: 'wx'});
        files.push(secondPath);
        const both = (...args) => promisify(execFile)('dnf', ['-q', '--repo=rpmbridge*', ...args]);
        const beforeGroups = requests;
        const listed = (await both('repo', 'list')).stdout;
        assert.match(listed, /^rpmbridge\s/m);
        assert.match(listed, /^rpmbridge-unsigned\s/m);
        assert.equal(requests, beforeGroups);
        await assert.rejects(both('repoquery'), /Conflicting RPM.*signed-copy/);
        assert((await runDnf('repoquery')).stdout.includes(packageName));
        rmSync(secondPath);
        if (process.argv.includes('--transaction')) {
            const install = repo => promisify(execFile)(
                'dnf', [ '-y', '--repo=' + repo, '--setopt=tsflags=test', 'install', id ],
                {timeout : 30000});
            writeFileSync(path, preview.stdout);
            await assert.rejects(install('rpmbridge'), /not signed|unsigned|signature verification failed/i);
            writeFileSync(path, consent.stdout);
            await install('rpmbridge-unsigned');
        }
        await command('remove', id);
        assert(!existsSync(work));
        const names = [ 'a', 'b', 'c', 'd', 'e' ].map(suffix => 'fixture-' + process.pid + '-' + suffix);
        for (const name of names) {
            const path = '/etc/rpmbridge/sources.d/' + name + '.toml';
            writeFileSync(path, cfg.replace('/manifest', '/parallel-' + name), {flag : 'wx'});
            files.push(path);
        }
        // The first worker waits until a fifth job starts in a pool of four.
        await promisify(execFile)('dnf', ['--repo=rpmbridge', 'repoquery' ],
                                  {timeout : 15000});
        assert.equal(waiting.length, 2);
        const aggregate = await promisify(execFile)('dnf', ['-q', '--repo=rpmbridge', 'repoquery']);
        assert.equal(aggregate.stdout.trim().split('\n').length, 1);
        const userHome = mkdtempSync('/tmp/rpmbridge-user-');
        try {
            const nobody = Number(execFileSync('id', ['-u', 'nobody']));
            chownSync(userHome, nobody, -1);
            const userQuery = (...args) => promisify(execFile)('runuser', [
                '-u', 'nobody', '--', 'env', 'HOME=' + userHome, 'XDG_CACHE_HOME=' + userHome,
                'dnf', '-q', '--setopt=cachedir=' + userHome + '/cache', '--repo=rpmbridge', ...args, 'repoquery'
            ], {cwd: '/tmp'});
            assert.equal((await userQuery()).stdout, aggregate.stdout);
            const afterCold = requests;
            assert.equal((await userQuery('-C')).stdout, aggregate.stdout);
            assert.equal((await userQuery()).stdout, aggregate.stdout);
            assert.equal(requests, afterCold);
        } finally {
            rmSync(userHome, {recursive: true, force: true});
        }
        const conflicting = '/etc/rpmbridge/sources.d/' + names[0] + '.toml';
        const first = readFileSync(conflicting, 'utf8');
        const merged = '/var/cache/rpmbridge/work/merged-rpmbridge/group.current';
        const generation = readlinkSync(merged);
        assert((await runDnf('-C','repoquery')).stdout.includes(packageName));
        assert.equal(readlinkSync(merged), generation);
        writeFileSync(generation + '/owners', 'corrupt');
        assert((await runDnf('-C','repoquery')).stdout.includes(packageName));
        assert.notEqual(readlinkSync(merged), generation);
        const different = '\n[checksum]\nprovider = "config"\nsha256 = "' + sha('different') + '"\n';
        writeFileSync(conflicting, first + different);
        await assert.rejects(runDnf('repoquery'), /Conflicting checksums.*fixture-.*-a.*fixture-.*-b/);
        writeFileSync(conflicting, first);
        for (const name of names) {
            files.push('/etc/rpmbridge/sources.d/' + name + '.toml.disabled');
            await command('disable', name);
        }
        const target = 'target-' + process.pid;
        const targetPath = '/etc/rpmbridge/sources.d/' + target + '.toml';
        writeFileSync(targetPath, cfg.replace('/manifest', '/fc${releasever}/${basearch}/manifest'), {flag: 'wx'});
        files.push(targetPath);
        const query = (...options) => promisify(execFile)('dnf', [...options, '--repo=rpmbridge', 'repoquery']);
        assert((await query('--releasever=44')).stdout.includes(packageName));
        assert((await query('--releasever=44')).stdout.includes(packageName));
        assert((await query('--releasever=44', '-C')).stdout.includes(packageName));
        assert.deepEqual(targetRequests, ['/fc44/x86_64/manifest']);
        assert((await query('--releasever=44', '--refresh')).stdout.includes(packageName));
        assert.match((await query('--releasever=45', '-C', '--setopt=skip_if_unavailable=true')).stderr,
                     /Skipping unavailable source/);
        await assert.rejects(query('--releasever=45', '-C', '--setopt=skip_if_unavailable=false'), /No cached metadata/);
        assert((await query('--releasever=45')).stdout.includes(packageName));
        assert.deepEqual(targetRequests, ['/fc44/x86_64/manifest', '/fc44/x86_64/manifest', '/fc45/x86_64/manifest']);
        scenario = 'limited';
        const limited = await query('--releasever=44', '--refresh', '--setopt=skip_if_unavailable=true');
        assert(!limited.stdout.includes(packageName));
        assert.match(limited.stderr, /Skipping unavailable source/);
        const beforeRetry = requests;
        assert((await query('--releasever=44', '-C')).stdout.includes(packageName));
        const missing = await query('--releasever=46', '--refresh');
        assert(!missing.stdout.includes(packageName));
        assert.match(missing.stderr, /Skipping unavailable source/);
        await assert.rejects(query('--releasever=44', '--refresh', '--setopt=rpmbridge.skip_if_unavailable=false'));
        assert.equal(requests, beforeRetry);
        scenario = 'valid';
        await command('remove', target);
        await command('enable', names[0]);
        const offline = 'outage-' + process.pid;
        const offlinePath = '/etc/rpmbridge/sources.d/' + offline + '.toml';
        writeFileSync(offlinePath, cfg.replace('/manifest', '/unavailable'), {flag : 'wx'});
        files.push(offlinePath);
        const repo = 'rpmbridge';
        const args = [ '--repo=' + repo, '-q', 'repoquery' ];
        const result = await promisify(execFile)('dnf', args, {timeout : 15000});
        assert(result.stderr.includes('Skipping unavailable source ' + offline));
        assert(result.stdout.includes(packageName));
        await assert.rejects(promisify(execFile)('dnf', [ '--setopt=skip_if_unavailable=false', ...args ]), /HTTP 503/);
        const overridden = await promisify(execFile)('dnf', [
            '--setopt=skip_if_unavailable=false', '--setopt=' + repo + '.skip_if_unavailable=true', ...args ]);
        assert(overridden.stdout.includes(packageName));
        assert.match(overridden.stderr, /Skipping unavailable source/);
        await assert.rejects(
            promisify(execFile)('dnf', [ '--setopt=' + repo + '.skip_if_unavailable=false', ...args ]),
            /HTTP 503/);
        await assert.rejects(command('check', offline), /HTTP 503/);
        writeFileSync(offlinePath, cfg.replace('/manifest', '/invalid-json'));
        assert((await promisify(execFile)('dnf', args)).stderr.includes('Skipping unavailable source ' + offline));
        await assert.rejects(
            promisify(execFile)('dnf', [ '--setopt=' + repo + '.skip_if_unavailable=false', ...args ]),
            /Invalid API JSON/);
    }
    console.log('HTTPS, conditional requests, concurrent refresh, cleanup and offline recovery passed');
} finally {
    for (const file of files)
        rmSync(file, {force : true});
    server?.close();
    rmSync(anchor, {force : true});
    execFileSync('update-ca-trust', [ 'extract' ]);
    rmSync(tmp, {recursive : true, force : true});
}
