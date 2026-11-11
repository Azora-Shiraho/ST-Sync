#!/usr/bin/env python3
"""Offline archive/source preflight only. Never install, execute packages or claim a bundle."""
import argparse
import base64
import hashlib
import io
import json
import os
from pathlib import Path, PurePosixPath
import re
import stat
import sys
import tarfile

COMMIT = '06bde939fb1e9c4c8d8641d810f0a916b5bce127'
MANIFEST_SHA256 = 'be8b6ffced2a2c3932a2a3dd7ba787e3c2e783c5a26da35cecad7a76b9091bf6'
MAX_ARCHIVE = 128 * 1024 * 1024
MAX_UNPACKED = 512 * 1024 * 1024

# Exact alternate tar roots from SRI-matched archives in the pinned lock.
# Name, version and the complete integrity must all match; no root inference.
FIXED_ARCHIVE_ROOTS = {
    ('@types/archiver', '6.0.3', 'sha512-a6wUll6k3zX6qs5KlxIggs1P1JcYJaTCx2gnlr+f0S1yd2DoaEwoIK10HmBaLnZwWneBz+JBm0dwcZu0zECBcQ=='): 'archiver',
    ('@types/body-parser', '1.19.5', 'sha512-fB3Zu92ucau0iQ0JMCFQE7b/dv8Ot07NI3KaZIkIUNXq82k4eBAqUaneXfleGY9JWskeS9y+u0nXMyspcuQrCg=='): 'body-parser',
    ('@types/bytes', '3.1.5', 'sha512-VgZkrJckypj85YxEsEavcMmmSOIzkUHqWmM4CCyia5dc54YwsXzJ5uT4fYxBQNEXx+oF1krlhgCbvfubXqZYsQ=='): 'bytes',
    ('@types/cacheable-request', '6.0.3', 'sha512-IQ3EbTzGxIigb1I3qPZc1rWJnH0BmSKv5QYTalEwweFvyBDLSAe24zP0le/hyi7ecGfZVlIVAg4BZqb8WBwKqw=='): 'cacheable-request',
    ('@types/command-exists', '1.2.3', 'sha512-PpbaE2XWLaWYboXD6k70TcXO/OdOyyRFq5TVpmlUELNxdkkmXU9fkImNosmXU1DtsNrqdUgWd/nJQYXgwmtdXQ=='): 'command-exists',
    ('@types/compression', '1.8.1', 'sha512-kCFuWS0ebDbmxs0AXYn6e2r2nrGAb5KwQhknjSPSPgJcGd8+HVSILlUyFhGqML2gk39HcG7D1ydW9/qpYkN00Q=='): 'compression',
    ('@types/connect', '3.4.38', 'sha512-K6uROf1LD88uDQqJCktA4yzL1YYAK6NgfsI0v/mTgyPKWsX1CnJ0XPSDhViejru1GcRkLWb8RlzFYJRqGUbaug=='): 'connect',
    ('@types/cookie-parser', '1.4.9', 'sha512-tGZiZ2Gtc4m3wIdLkZ8mkj1T6CEHb35+VApbL2T14Dew8HA7c+04dmKqsKRNC+8RJPm16JEK0tFSwdZqubfc4g=='): 'cookie-parser',
    ('@types/cookie-session', '2.0.49', 'sha512-4E/bBjlqLhU5l4iGPR+NkVJH593hpNsT4dC3DJDr+ODm6Qpe13kZQVkezRIb+TYDXaBMemS3yLQ+0leba3jlkQ=='): 'cookie-session',
    ('@types/cors', '2.8.19', 'sha512-mFNylyeyqN93lfe/9CSxOGREz8cpzAhH+E93xJ4xWQf62V8sQ/24reV2nyzUWM6H6Xji+GGHpkbLe7pVoUEskg=='): 'cors',
    ('@types/deno', '2.3.0', 'sha512-/4SyefQpKjwNKGkq9qG3Ln7MazfbWKvydyVFBnXzP5OQA4u1paoFtaOe1iHKycIWHHkhYag0lPxyheThV1ijzw=='): 'deno',
    ('@types/eslint', '9.6.1', 'sha512-FXx2pKgId/WyYo2jXw63kk7/+TY7u7AziEJxJAnSFzHlqTAS3Ync6SvgYAN/k4/PQpnnVuzoMuVnByKK2qp0ag=='): 'eslint',
    ('@types/eslint-scope', '3.7.7', 'sha512-MzMFlSLBqNF2gcHWO0G1vP/YQyfvrxZ0bF+u7mzUdZ1/xK4A4sru+nraZz5i3iEIk1l1uyicaDVTB4QbbEkAYg=='): 'eslint-scope',
    ('@types/estree', '1.0.8', 'sha512-dWHzHa2WqEXI/O1E9OjrocMTKJl2mSrEolh1Iomrv6U+JuNwaHXsXx9bLu5gG7BUWFIN0skIQJQ/L1rIex4X6w=='): 'estree',
    ('@types/express', '4.17.23', 'sha512-Crp6WY9aTYP3qPi2wGDo9iUe/rceX01UMhnF1jmwDcKCFM6cx7YhGP/Mpr3y9AASpfHixIG0E6azCcL5OcDHsQ=='): 'express v4.17',
    ('@types/express-serve-static-core', '4.19.6', 'sha512-N4LZ2xG7DatVqhCZzOGb1Yi5lMbXSZcmdLDe9EzSndPV2HpWYWzRbaerl2n27irrm94EPpprqa8KpskPT085+A=='): 'express-serve-static-core v4.19',
    ('@types/http-cache-semantics', '4.0.2', 'sha512-FD+nQWA2zJjh4L9+pFXqWOi0Hs1ryBCfI+985NjluQ1p8EYtoLvjLOKidXBtZ4/IcxDX4o8/E8qDS3540tNliw=='): 'http-cache-semantics',
    ('@types/http-errors', '2.0.4', 'sha512-D0CFMMtydbJAegzOyHjtiKPLlvnm3iTZyZRSZoLq2mRhDdmLfIWOCYPfQJ4cu2erKghU++QvjcUjp/5h7hESpA=='): 'http-errors',
    ('@types/jquery', '3.5.33', 'sha512-SeyVJXlCZpEki5F0ghuYe+L+PprQta6nRZqhONt9F13dWBtR/ftoaIbdRQ7cis7womE+X2LKhsDdDtkkDhJS6g=='): 'jquery',
    ('@types/jquery-cropper', '1.0.4', 'sha512-YMyUoY+rhB8yc3xM1B/daNaSq5+q93rzvRx6HP8K9mmvXEviTH3/rldlYNCGd0TmE/kLlZYJsruYhu9wY350PA=='): 'jquery-cropper',
    ('@types/jquery.transit', '0.9.33', 'sha512-gEDi1Lw7qfHFxtcnm2dg0F3Z5yG+84Sn0gDpGbd+u+r2RxsCcdQzfUmFKzHGBjWflZ9CXOZiAkenKOSvwLITrg=='): 'jquery.transit',
    ('@types/jqueryui', '1.12.24', 'sha512-E2sGULwzMhg4kAeOV+gYcXjg988RuPkviWCt09jLe6GGK9sHM7dTqS8H7JMuUWoZQBucIBzBAgM5o/ezKUFkeg=='): 'jqueryui',
    ('@types/json-schema', '7.0.15', 'sha512-5+fP8P8MFNC+AyZCDxrB2pkZFPGzqQWUzpSeuuVLvm8VMcorNYavBqoFcxK8bQz4Qsbn4oUEEem4wDLfcysGHA=='): 'json-schema',
    ('@types/keygrip', '1.0.6', 'sha512-lZuNAY9xeJt7Bx4t4dx0rYCDqGPW8RXhQZK1td7d4H6E9zYbLoOtjBvfwdTKpsyxQI/2jv+armjX/RW+ZNpXOQ=='): 'keygrip',
    ('@types/keyv', '3.1.4', 'sha512-BQ5aZNSCpj7D6K2ksrRCTmKRLEpnPvWDiLPfoGyhZ++8YtiK9d/3DBKPJgry359X/P1PfruyYwvnvwFjuEiEIg=='): 'keyv',
    ('@types/lodash', '4.17.24', 'sha512-gIW7lQLZbue7lRSWEFql49QJJWThrTFFeIMJdp3eH4tKoxm1OvEPg02rm4wCCSHS0cL3/Fizimb35b7k8atwsQ=='): 'lodash',
    ('@types/long', '4.0.2', 'sha512-MqTGEo5bj5t157U6fA/BiDynNkn0YknVdh48CMPkTSpFTVmvao5UQmm7uEF6xBEo7qIMAlY/JSleYaE6VOdpaA=='): 'long',
    ('@types/mime', '1.3.5', 'sha512-/pyBZWSLD2n0dcHE3hq8s8ZvcETHtEuF+3E7XVt0Ig2nvsVQXdghHVcEkIWjy9A0wKfTn97a/PSDYohKIlnP/w=='): 'mime v1.3',
    ('@types/mime-types', '3.0.1', 'sha512-xRMsfuQbnRq1Ef+C+RKaENOxXX87Ygl38W1vDfPHRku02TgQr+Qd8iivLtAMcR0KF5/29xlnFihkTlbqFrGOVQ=='): 'mime-types',
    ('@types/multer', '2.1.0', 'sha512-zYZb0+nJhOHtPpGDb3vqPjwpdeGlGC157VpkqNQL+UU2qwoacoQ7MpsAmUptI/0Oa127X32JzWDqQVEXp2RcIA=='): 'multer',
    ('@types/node', '16.9.1', 'sha512-QpLcX9ZSsq3YYUUnD3nFDY8H7wctAhQj/TFKL8Ya8v5fMm3CFXxo8zStsLAl780ltoYoo1WvKUVGBQK+1ifr7g=='): 'node',
    ('@types/node', '18.19.84', 'sha512-ACYy2HGcZPHxEeWTqowTF7dhXN+JU1o7Gr4b41klnn6pj2LD6rsiGqSZojMdk1Jh2ys3m76ap+ae1vvE4+5+vg=='): 'node v18.19',
    ('@types/node-fetch', '2.6.11', 'sha512-24xFj9R5+rfQJLRyM56qh+wnVSYhyXC2tkoBndtY0U+vubqNsYXGjufB2nn8Q6gt0LrARwL6UBtMCSVCwl4B1g=='): 'node-fetch',
    ('@types/node-persist', '3.1.8', 'sha512-QLidg6/SadZYPrTKxtxL1A85XBoQlG40bhoMdhu6DH6+eNCMr2j+RGfFZ9I9+IY8W/PDwQonJ+iBWD62jZjMfg=='): 'node-persist',
    ('@types/png-chunk-text', '1.0.3', 'sha512-7keEFz73uNJ9Ar1XMCNnHEXT9pICJnouMQCCYgBEmHMgdkXaQzSTmSvr6tUDSqgdEgmlRAxZd97wprgliyZoCg=='): 'png-chunk-text',
    ('@types/png-chunks-extract', '1.0.2', 'sha512-z6djfFIbrrddtunoMJBOPlyZrnmeuG1kkvHUNi2QfpOb+JMMLuLliHHTmMyRi7k7LiTAut0HbdGCF6ibDtQAHQ=='): 'png-chunks-extract',
    ('@types/qs', '6.9.16', 'sha512-7i+zxXdPD0T4cKDuxCUXJ4wHcsJLwENa6Z3dCu8cfCK743OGy5Nu1RmAGqDPsoTDINVEcdXKRvR/zre+P2Ku1A=='): 'qs',
    ('@types/range-parser', '1.2.7', 'sha512-hKormJbkJqzQGhziax5PItDUTMAM9uE2XXQmM37dyd4hVM+5aVl7oVxMVUiVQn2oCQFN/LKCZdvSM0pFRqbSmQ=='): 'range-parser',
    ('@types/readdir-glob', '1.1.5', 'sha512-raiuEPUYqXu+nvtY2Pe8s8FEmZ3x5yAH4VkLdihcPdalvsHltomrRC9BzuStrJ9yk06470hS0Crw0f1pXqD+Hg=='): 'readdir-glob',
    ('@types/response-time', '2.3.9', 'sha512-w5i5/y/1N3hkSBru1dat7Pf/YzdFLAANbKR78i2VIPnKw1Ub2ZNXE/n3K4v1BBMIIbAccgxpGZT8lIuLW284Dw=='): 'response-time',
    ('@types/responselike', '1.0.1', 'sha512-TiGnitEDxj2X0j+98Eqk5lv/Cij8oHd32bU4D/Yw6AOq7vvTk0gSD2GPj0G/HkvhMoVsdlhYF4yqqlyPBTM6Sg=='): 'responselike',
    ('@types/select2', '4.0.63', 'sha512-/DXUfPSj3iVTGlRYRYPCFKKSogAGP/j+Z0fIMXbBiBtmmZj0WH7vnfNuckafq9C43KnqPPQW2TI/Rj/vTSGnQQ=='): 'select2',
    ('@types/semver', '7.7.1', 'sha512-FmgJfu+MOcQ370SD0ev7EI8TlCAfKYU+B4m5T3yXc1CiRN94g/SZPtsCkk506aUDtlMnFZvasDwHHUcZUEaYuA=='): 'semver',
    ('@types/send', '0.17.4', 'sha512-x2EM6TJOybec7c52BX0ZspPodMsQUd5L6PRwOunVyVUhXiBSKf3AezDL8Dgvgt5o0UfKNfuA0eMLr2wLT4AiBA=='): 'send',
    ('@types/serve-static', '1.15.7', 'sha512-W8Ym+h8nhuRwaKPaDw34QUkwsGi6Rc4yYqvKFo5rm2FUEhCFbzVWrxXUxuKK8TASjWsysJY0nsmNCGhCOIsrOw=='): 'serve-static',
    ('@types/sizzle', '2.3.8', 'sha512-0vWLNK2D5MT9dg0iOo8GlKguPAU02QjmZitPEsXRuJXU/OGIOt9vT9Fc26wtYuavLxtO45v9PGleoL9Z0k1LHg=='): 'sizzle',
    ('@types/toastr', '2.1.43', 'sha512-sLC2fr2OXeE1iyhUixpQ64wQ2tA26awmLidn4tXTLBz4yP/VhtYUKHpmiIyDtztKkHjucdiTLH8F5uRRyhNi2Q=='): 'toastr',
    ('@types/trusted-types', '2.0.7', 'sha512-ScaPdn1dQczgbl0QFTeTOmVHFULt394XJgOQNoyVhZ6r2vLnMLJfBPd53SB52T/3G36VI1/g2MZaX0cwDuXsfw=='): 'trusted-types',
    ('@types/write-file-atomic', '4.0.3', 'sha512-qdo+vZRchyJIHNeuI1nrpsLw+hnkgqP/8mlaN6Wle/NKhydHmUN9l4p3ZE8yP90AJNJW4uB8HQhedb4f1vNayQ=='): 'write-file-atomic',
    ('@types/yargs', '17.0.33', 'sha512-WpxBCKWPLr4xSsHgz511rFJAM+wS28w2zEO1QDNY5zM/S8ok70NNfztH0xwhqKyaK0OHCbN98LDAZuy1ctxDkA=='): 'yargs',
    ('@types/yargs-parser', '21.0.3', 'sha512-I4q9QU9MQv4oEOz4tAHJtNz1cwuLxn2F3xcc2iV5WdqLPpUnj30aUuxt1mAxYTG+oe8CZMV/+6rU4S4gRDzqtQ=='): 'yargs-parser',
    ('@types/yauzl', '2.10.3', 'sha512-oJoftv0LSuaDZE3Le4DbKX+KS9G36NzOeSap90UIK0yMA/NhKJhqlSGtNDORNRaIbQfzjXDrQa0ytJ6mNRGz/Q=='): 'yauzl',
    ('busboy', '1.6.0', 'sha512-8SFQbg/0hQ9xy3UNTB0YEnsNBbWfhf7RtnzpL7TkBiTBRfrQ9Fxcnz7VJsleJpyp6rVLvXiuORqjlHi5q+PYuA=='): 'mscdex-busboy-9aadb7a',
    ('streamsearch', '1.1.0', 'sha512-Mcc5wHehp9aXz1ax6bZUyY5afg9u2rv5cqQI3mRrYkGC8rW2hM02jWuwjtL++LS5qinSyhj2QfLyNsuc+VsExg=='): 'mscdex-streamsearch-b9e9b39',
}


def require(condition, message):
    if not condition:
        raise ValueError(message)


def canonical(name):
    require(isinstance(name, str) and name and not re.search(r'[\\\x00-\x1f\x7f:?#%]', name), 'Unsafe path')
    require(not name.startswith('/') and all(p not in ('', '.', '..') for p in name.split('/')), 'Noncanonical path')
    return name


def checked(path, directory=False):
    # Explicitly reject symlinks in every existing ancestor, including the root argument.
    path = Path(os.path.abspath(path))
    for component in reversed((path, *path.parents)):
        mode = component.lstat().st_mode
        require(not stat.S_ISLNK(mode), 'Symlink forbidden: ' + str(component))
    mode = path.stat().st_mode
    require(stat.S_ISDIR(mode) if directory else stat.S_ISREG(mode), 'Wrong file type: ' + str(path))
    return path


def read_file(path, limit=MAX_ARCHIVE):
    path = checked(path)
    require(path.stat().st_size <= limit, 'File exceeds limit')
    with path.open('rb') as stream:
        data = stream.read(limit + 1)
    require(len(data) <= limit, 'File exceeds limit')
    return data


def source_inputs(root, manifest_path):
    root = checked(root, True)
    raw = read_file(manifest_path)
    require(hashlib.sha256(raw).hexdigest() == MANIFEST_SHA256, 'Pinned manifest digest mismatch')
    rows = json.loads(raw)
    require(len(rows) == 204, 'Source count mismatch')
    selected = {}
    for row in rows:
        name = canonical(row['path'])
        require(row['url'] == f'https://github.com/SillyTavern/SillyTavern/blob/{COMMIT}/{name}', 'Source URL mismatch')
        data = read_file(root / name)
        require(len(data) == row['bytes'] and hashlib.sha256(data).hexdigest() == row['sha256'], 'Source digest mismatch: ' + name)
        require(hashlib.sha1(b'blob ' + str(len(data)).encode() + b'\0' + data).hexdigest() == row['git_blob_sha'], 'Git identity mismatch')
        if name in ('package-lock.json', 'package.json'):
            selected[name] = json.loads(data)
    require(selected['package.json']['version'] == '1.19.0', 'Unexpected application version')
    return selected['package-lock.json']


def lock_plan(lock):
    require(lock['lockfileVersion'] == 3, 'Unexpected lock version')
    plan = []
    for name, row in sorted(lock['packages'].items()):
        if not name:
            continue
        canonical(name)
        require(name.startswith('node_modules/'), 'Unexpected lock path')
        require(not row.get('link'), 'Linked package forbidden')
        require(row.get('resolved', '').startswith('https://registry.npmjs.org/'), 'Nonregistry dependency')
        integrity = row.get('integrity', '')
        require(re.fullmatch(r'sha512-[A-Za-z0-9+/]{86}==', integrity), 'Unsupported integrity')
        digest = base64.b64decode(integrity[7:], validate=True)
        require(len(digest) == 64, 'Bad integrity length')
        package_name = row.get('name') or name.rsplit('node_modules/', 1)[1]
        plan.append({'path': name, 'name': package_name, 'version': row['version'],
                     'resolved': row['resolved'], 'integrity': integrity,
                     'archive': digest.hex() + '.tgz'})
    return plan


def verify_archive(data, row):
    require(len(data) <= MAX_ARCHIVE, 'Archive exceeds limit')
    actual = 'sha512-' + base64.b64encode(hashlib.sha512(data).digest()).decode()
    require(actual == row['integrity'], 'Archive integrity mismatch: ' + row['path'])
    root = FIXED_ARCHIVE_ROOTS.get((row['name'], row['version'], row['integrity']), 'package')
    canonical(root)
    require('/' not in root, 'Unsupported archive root')
    metadata_path = root + '/package.json'
    total = 0
    seen = set()
    files = set()
    directories = set()
    package = None
    with tarfile.open(fileobj=io.BytesIO(data), mode='r:gz') as archive:
        for member in archive:
            require(len(seen) < 50000, 'Too many archive entries')
            name = canonical(member.name.rstrip('/') if member.isdir() else member.name)
            require(name == root or name.startswith(root + '/'), 'Archive prefix escape')
            require(name not in seen, 'Duplicate archive path')
            seen.add(name)
            require(member.isdir() or member.isfile(), 'Archive special file/link forbidden')
            require(not member.mode & 0o6000, 'Archive set-id bits forbidden')
            ancestors = list(PurePosixPath(name).parents)[:-1]
            require(not any(str(p) in files for p in ancestors), 'Archive file/directory conflict')
            directories.update(str(p) for p in ancestors)
            if member.isfile():
                require(name not in directories, 'Archive file/directory conflict')
                files.add(name)
                total += member.size
                require(0 <= member.size and total <= MAX_UNPACKED, 'Expanded archive exceeds limit')
                # Consume every payload to detect truncation before accepting metadata.
                stream = archive.extractfile(member)
                length = 0
                chunks = []
                if name == metadata_path:
                    require(member.size < 1024 * 1024, 'Package metadata exceeds limit')
                while True:
                    chunk = stream.read(65536)
                    if not chunk:
                        break
                    length += len(chunk)
                    if name == metadata_path:
                        chunks.append(chunk)
                require(length == member.size, 'Truncated archive file')
                if name == metadata_path:
                    package = json.loads(b''.join(chunks))
            else:
                directories.add(name)
    require(package is not None, 'Package metadata missing')
    require(package.get('name') == row['name'] and package.get('version') == row['version'], 'Package identity mismatch')
    return {'files': len(files), 'unpackedBytes': total}


def fresh_report(output, report, protected):
    output = Path(os.path.abspath(output))
    checked(output.parent, True)
    for root in protected:
        root = Path(os.path.abspath(root))
        require(output != root and root not in output.parents, 'Output overlaps protected input')
    with output.open('x', encoding='utf-8') as stream:
        json.dump(report, stream, ensure_ascii=False, sort_keys=True, indent=2)
        stream.write('\n')


def prepare(source, manifest, archives=None):
    plan = lock_plan(source_inputs(source, manifest))
    require(len(plan) == 829, 'Pinned lock package count mismatch')
    archive_root = checked(archives, True) if archives else None
    verified, missing = [], []
    for row in plan:
        candidate = archive_root / row['archive'] if archive_root else None
        if candidate is None or not os.path.lexists(candidate):
            missing.append(row['path'])
        else:
            metadata = verify_archive(read_file(candidate), row)
            verified.append({'path': row['path'], **metadata})
    return {'schemaVersion': 1, 'commit': COMMIT, 'applicationVersion': '1.19.0',
            'verifiedSourceFiles': 204, 'scope': 'conservative-full-lock-archive-preflight',
            'lockedPackagePaths': len(plan), 'uniqueArchives': len({r['archive'] for r in plan}),
            'plan': plan, 'verifiedArchives': verified, 'missingPackagePaths': missing,
            'status': 'missing-archives' if missing else 'archives-verified-build-not-performed',
            'blockers': ['No verified installed dependency tree or actual webpack toolchain execution.',
                         'Source manifest covers 204 files, not a complete official build checkout.',
                         'Official config/server utility import closure must be verified before executing the unchanged config.',
                         'Archive readiness does not validate peer/platform/native/postinstall behavior.',
                         'Generated bundle, output graph and browser execution remain unverified.'],
            'bundleProduced': False, 'toolchainExecuted': False, 'runtimeExecuted': False,
            'runtimeClosureComplete': False, 'productionEnabled': False}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source', required=True)
    parser.add_argument('--manifest', default=str(Path(__file__).with_name('source-manifest.json')))
    parser.add_argument('--archives', help='Existing offline tgz directory; filenames are SHA-512 hex plus .tgz')
    parser.add_argument('--report', required=True, help='New file outside all input trees; existing parent required')
    args = parser.parse_args()
    protected = [args.source, args.manifest] + ([args.archives] if args.archives else [])
    report = prepare(args.source, args.manifest, args.archives)
    fresh_report(args.report, report, protected)
    print(json.dumps({k: report[k] for k in ('status', 'lockedPackagePaths', 'uniqueArchives', 'bundleProduced')}))
    return 2 if report['missingPackagePaths'] else 3

if __name__ == '__main__':
    try:
        sys.exit(main())
    except (ValueError, OSError, KeyError, tarfile.TarError) as error:
        print('Prerequisite verification failed: ' + str(error), file=sys.stderr)
        sys.exit(1)
