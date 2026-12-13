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
    readlinkSync,
    rmSync,
    writeFileSync,
    utimesSync,
    mkdirSync,
    copyFileSync
} from 'node:fs';
import {createServer} from 'node:https';
import {promisify} from 'node:util';

assert(existsSync('/run/.containerenv'), 'Use a disposable Podman container');
const [fixture, prepare] = process.argv.slice(2);
let rpm = readFileSync(fixture);
const tmp = mkdtempSync('/tmp/rpmbridge-');
const anchor = '/etc/pki/ca-trust/source/anchors/' + tmp.split('/').pop() + '.crt';
const sha = data => createHash('sha256').update(data).digest('hex');
const cache = tmp + '/cache';
let scenario = 'valid', manifestRequests = 0, conditional = 0, full = 0, ranges = 0;
let url, server, interrupt, requests = 0;
const waiting = [];
const targetRequests = [];
const files = [];
try {
    execFileSync('openssl',
                 [
                     'req', '-x509', '-newkey', 'rsa:2048', '-nodes', '-days', '1', '-subj', '/CN=localhost',
                     '-addext', 'subjectAltName=IP:127.0.0.1', '-keyout', tmp + '/key', '-out', tmp + '/cert'
                 ],
                 {stdio : 'ignore'});
    copyFileSync(tmp + '/cert', anchor);
    execFileSync('update-ca-trust', [ 'extract' ]);
    server = createServer({cert : readFileSync(anchor), key : readFileSync(tmp + '/key')}, (req, res) => {
        requests++;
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
        assert.equal(req.url, '/test.rpm');
        if (!req.headers.range) {
            full++;
            return res.writeHead(200).end(scenario === 'substitute' ? Buffer.alloc(rpm.length) : rpm);
        }
        ranges++;
        const [, start, end] = /^bytes=(\d+)-(\d+)$/.exec(req.headers.range).map(Number);
        assert(end < rpm.length - 1);
        if (scenario === 'ignored' || scenario === 'fallback')
            return res.writeHead(200).end(scenario === 'substitute' ? Buffer.alloc(rpm.length) : rpm);
        const total = scenario === 'changed' ? rpm.length + 1 : rpm.length;
        res.writeHead(206, {'Content-Range' : 'bytes ' + start + '-' + end + '/' + total});
        if (scenario === 'disconnect')
            return res.destroy();
        if (scenario === 'bad-magic')
            return res.end(Buffer.alloc(end - start + 1));
        res.end(rpm.subarray(start, scenario === 'short' ? end : end + 1));
    });
    await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
    url = 'https://127.0.0.1:' + server.address().port;
    const cfg = readFileSync(new URL("./fixtures/config/https.toml", import.meta.url), "utf8")
                    .replace("{origin}", url);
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
            const repos = [];
            for (let i = 0; i < count; ++i) {
                const id = 'bench-' + process.pid + '-' + count + '-' + i;
                const path = '/etc/rpmbridge/sources.d/' + id + '.toml';
                writeFileSync(path, cfg, {flag : 'wx'});
                files.push(path);
                repos.push('--repo=rpmbridge-' + id);
            }
            await measure(count + ' cold', ...repos);
            const coldRequests = requests;
            await measure(count + ' warm', ...repos);
            assert.equal(requests, coldRequests);
            await measure(count + ' offline', '-C', ...repos);
            await measure(count + ' refresh', '--refresh', ...repos);
        }
        const outage = '/etc/rpmbridge/sources.d/bench-outage.toml';
        writeFileSync(outage, cfg.replace('/manifest', '/unavailable'), {flag : 'wx'});
        files.push(outage);
        await measure('outage', '--repo=rpmbridge-bench-outage', '--repo=rpmbridge-bench-' + process.pid + '-1-0');
        for (const file of files.splice(0))
            rmSync(file);
        manifestRequests = ranges = conditional = 0;
    }
    if (process.argv.includes('--signed')) {
        const bundle = process.argv[process.argv.indexOf('--signed') + 1];
        const path = '/etc/rpmbridge/sources.d/signed-fixture.toml';
        const pkg = 'rpmbridge-fixture';
        const transact = op => promisify(execFile)(
            'dnf', [ '-y', '--refresh', '--repo=rpmbridge-signed-fixture', op, pkg ], {timeout : 30000});
        writeFileSync(path, cfg, {flag : 'wx'});
        files.push(path);
        rpm = readFileSync(bundle + '/1.rpm');
        await assert.rejects(transact('install'), /key|signature/i);
        execFileSync('rpm', ['--import', bundle + '/key.asc']);
        await transact('install');
        const installed = () => readFileSync('/usr/share/rpmbridge-fixture/version', 'utf8').trim();
        assert.equal(installed(), '1');
        rpm = readFileSync(bundle + '/2.rpm');
        scenario = 'substitute';
        await assert.rejects(transact('upgrade'), /checksum|digest/i);
        assert.equal(installed(), '1');
        scenario = 'valid';
        await transact('upgrade');
        assert.equal(installed(), '2');
        await transact('remove');
        rmSync(path);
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
        const local = '/etc/rpmbridge/profiles.d/fixture' + process.pid + '.toml';
        const profile = readFileSync('/usr/share/rpmbridge/profiles/forgejo.toml', 'utf8');
        writeFileSync(local, profile, {flag : 'wx'});
        files.push(local);
        writeFileSync(path, preview.stdout.replace('forgejo', 'fixture' + process.pid));
        const repoQuery = (...args) => promisify(execFile)('dnf', [ ...args, '--repo=rpmbridge-' + id, 'repoquery' ]);
        await Promise.all([repoQuery(), repoQuery()]);
        await repoQuery('-C');
        writeFileSync(local, profile.replace('$.tag_name', '$.other_tag'));
        await assert.rejects(repoQuery('-C'), /No cached metadata/);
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
        assert.match((await command('list')).stdout, /system cache/);
        const quiet = await promisify(execFile)('dnf', [ '--quiet', 'rpmbridge', 'list' ]);
        assert(!quiet.stdout.includes('system cache'));
        assert(preview.stdout.includes("package = '" + packageName + "'"));
        writeFileSync(path, preview.stdout.replace("package = '" + packageName + "'", "package = 'unexpected'"));
        await assert.rejects(command('check', id), /Expected package unexpected/);
        const mismatch = await promisify(execFile)('dnf', [ '--repo=rpmbridge-' + id, 'repoquery' ]);
        assert.match(mismatch.stderr, /Skipping unavailable repository/);
        assert(!mismatch.stdout.includes(packageName));
        writeFileSync(path, preview.stdout);
        const saved = '# keep me\n' + readFileSync(path, 'utf8');
        writeFileSync(path, saved + '\n[trust]\nmin_release_age = "72h"\n');
        scenario = 'delay';
        assert.match((await command('check', id)).stderr, /Waiting for desktop-v2.0 until/);
        assert.match((await command('list')).stdout, /Waiting for desktop-v2.0 until/);
        writeFileSync(path, saved);
        scenario = 'renamed';
        const refreshed = await promisify(execFile)('dnf', [ '--refresh', '--repo=rpmbridge-' + id, 'repoquery' ]);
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
        if (process.argv.includes('--transaction')) {
            const install = () => promisify(execFile)(
                'dnf', [ '-y', '--repo=rpmbridge-' + id, '--setopt=tsflags=test', 'install', id ],
                {timeout : 30000});
            writeFileSync(path, preview.stdout);
            await assert.rejects(install(), /not signed|unsigned|signature verification failed/i);
            writeFileSync(path, consent.stdout);
            await install();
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
        await promisify(execFile)('dnf', [...names.map(n => '--repo=rpmbridge-' + n), 'repoquery' ],
                                  {timeout : 15000});
        assert.equal(waiting.length, 2);
        const target = 'target-' + process.pid;
        const targetPath = '/etc/rpmbridge/sources.d/' + target + '.toml';
        writeFileSync(targetPath, cfg.replace('/manifest', '/fc${releasever}/${basearch}/manifest'), {flag: 'wx'});
        files.push(targetPath);
        const query = (...options) => promisify(execFile)('dnf', [...options, '--repo=rpmbridge-' + target, 'repoquery']);
        assert((await query('--releasever=44')).stdout.includes(packageName));
        assert((await query('--releasever=44')).stdout.includes(packageName));
        assert((await query('--releasever=44', '-C')).stdout.includes(packageName));
        assert.deepEqual(targetRequests, ['/fc44/x86_64/manifest']);
        assert((await query('--releasever=44', '--refresh')).stdout.includes(packageName));
        await assert.rejects(query('--releasever=45', '-C'), /No cached metadata/);
        assert((await query('--releasever=45')).stdout.includes(packageName));
        assert.deepEqual(targetRequests, ['/fc44/x86_64/manifest', '/fc44/x86_64/manifest', '/fc45/x86_64/manifest']);
        const offline = 'outage-' + process.pid;
        const offlinePath = '/etc/rpmbridge/sources.d/' + offline + '.toml';
        writeFileSync(offlinePath, cfg.replace('/manifest', '/unavailable'), {flag : 'wx'});
        files.push(offlinePath);
        const repo = 'rpmbridge-' + offline;
        const args = [ '--repo=' + repo, '--repo=rpmbridge-' + names[0], '-q', 'repoquery' ];
        const result = await promisify(execFile)('dnf', args, {timeout : 15000});
        assert(result.stderr.includes('Skipping unavailable repository ' + repo));
        assert(result.stdout.includes(packageName));
        await assert.rejects(
            promisify(execFile)('dnf', [ '--setopt=' + repo + '.skip_if_unavailable=false', ...args ]),
            /HTTP 503/);
        await assert.rejects(command('check', offline), /HTTP 503/);
        writeFileSync(offlinePath, cfg.replace('/manifest', '/invalid-json'));
        assert((await promisify(execFile)('dnf', args)).stderr.includes('Skipping unavailable repository ' + repo));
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
