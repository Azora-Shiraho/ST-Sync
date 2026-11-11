#!/usr/bin/env python3
"""Default CLI: offline source/archive preflight only; no install or execution.

The explicit extract_verified_archive API writes a verified member plan into a
new isolated directory. It does not resolve dependencies, execute lifecycle
scripts, start applications, or grant build/runtime/production qualification.
"""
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
MAX_ENTRIES = 50000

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

# Pinned identical two-member aliases only. All other dot paths and duplicates fail.
# raw_names are exact TarInfo member names after tar metadata processing, not header bytes.
FIXED_PATH_ALIASES = {
    ('agent-base', '7.1.3', 'sha512-jRR5wdylq8CkOe6hei19GGZnxM6rBGwFl3Bg0YItGDimvjGtAvdZk4Pu6Cl4u4Igsws4a1fd1Vq3ezrhn4KmFw=='): {'raw_names': ('package/./dist/index.js', 'package/dist/index.js'), 'target': 'package/dist/index.js', 'type': b'0', 'mode': 420, 'size': 7419, 'sha256': '5608043c77d87b74665a8097bc19879dc71b71a5c830805a17880b7676312ab8'},
    ('data-uri-to-buffer', '6.0.2', 'sha512-7hvf7/GW8e86rW0ptuwS3OcBGDjIi6SZva7hCyWC0yYry2cOPmLIjXAUHI6DK2HsnwJd9ifmt57i8eV2n4YNpw=='): {'raw_names': ('package/./dist/index.js', 'package/dist/index.js'), 'target': 'package/dist/index.js', 'type': b'0', 'mode': 420, 'size': 1836, 'sha256': '1cc60790a4179c75300b28251b92558e5e20c0488fc05fcfcb33f49c0aa3f750'},
    ('degenerator', '5.0.1', 'sha512-TllpMR/t0M5sqCXfj85i4XaAzxmS5tVA16dqvdkMwGmzI+dXLXnw3J+3Vdv7VKw+ThlTMboK6i9rnZ6Nntj5CQ=='): {'raw_names': ('package/./dist/index.js', 'package/dist/index.js'), 'target': 'package/dist/index.js', 'type': b'0', 'mode': 420, 'size': 884, 'sha256': '8fa57923cd354c8d29251cf0e2729525cb18bc9b7fd9d44722ed50d1f4db679f'},
    ('get-uri', '6.0.4', 'sha512-E1b1lFFLvLgak2whF2xDBcOy6NLVGZBqqjJjsIhvopKfWWEi64pLVTWWehV8KlLerZkfNTA95sTe2OdJKm1OzQ=='): {'raw_names': ('package/./dist/index.js', 'package/dist/index.js'), 'target': 'package/dist/index.js', 'type': b'0', 'mode': 420, 'size': 2144, 'sha256': 'b0c581ba1c341e54b28442add7ec7985114beac2fa665da40540b00d87b85481'},
    ('http-proxy-agent', '7.0.2', 'sha512-T1gkAiYYDWYx3V5Bmyu7HcfcvL7mUrTWiM6yOfa3PIphViJ/gFPbvidQ+veqSOHci/PxBcDabeUNCzpOODJZig=='): {'raw_names': ('package/./dist/index.js', 'package/dist/index.js'), 'target': 'package/dist/index.js', 'type': b'0', 'mode': 420, 'size': 6088, 'sha256': 'fd33b43da34da60d4914780e13fae5d52a7faaa996d687eea5335128de148627'},
    ('https-proxy-agent', '7.0.6', 'sha512-vK9P5/iUfdl95AI+JVyUuIcVtd4ofvtrOr3HNtM2yxC9bnMbEdp3x01OhQNnjb8IJYi38VlTE3mBXwcfvywuSw=='): {'raw_names': ('package/./dist/index.js', 'package/dist/index.js'), 'target': 'package/dist/index.js', 'type': b'0', 'mode': 420, 'size': 7451, 'sha256': '30165586fac3becbc9dbf2b7b5bdaa802a77ac34af9926208f6e94a3bd87ef31'},
    ('pac-proxy-agent', '7.2.0', 'sha512-TEB8ESquiLMc0lV8vcd5Ql/JAKAoyzHFXaStwjkzpOpC5Yv+pIzLfHvjTSdf3vpa2bMiUQrg9i6276yn8666aA=='): {'raw_names': ('package/./dist/index.js', 'package/dist/index.js'), 'target': 'package/dist/index.js', 'type': b'0', 'mode': 420, 'size': 9933, 'sha256': 'c9403a791f12bdabc3dc4657b6c5aec37874ac0c5c85c6571657f58dc8ff69bf'},
    ('pac-resolver', '7.0.1', 'sha512-5NPgf87AT2STgwa2ntRMr45jTKrYBGkVU36yT0ig/n/GMAa3oPqhZfIQ2kMEimReg0+t9kZViDVZ83qfVUlckg=='): {'raw_names': ('package/./dist/index.js', 'package/dist/index.js'), 'target': 'package/dist/index.js', 'type': b'0', 'mode': 420, 'size': 3519, 'sha256': '723399e475f896685df33592c8ab055fd5e7941f06d8bc7c314988363e204e1d'},
    ('proxy-agent', '6.5.0', 'sha512-TmatMXdr2KlRiA2CyDu8GqR8EjahTG3aY3nXjdzFyoZbmB8hrBsTyMezhULIXKnC0jpfjlmiZ3+EaCzoInSu/A=='): {'raw_names': ('package/./dist/index.js', 'package/dist/index.js'), 'target': 'package/dist/index.js', 'type': b'0', 'mode': 420, 'size': 5741, 'sha256': '7b322967ff011352cbba8a248db08a92f2fa5a9074329cde81e47d9644dcadad'},
    ('socks-proxy-agent', '8.0.5', 'sha512-HehCEsotFqbPW9sJ8WVYB6UbmIMv7kUUORIF2Nncq4VQvBfNBLibW9YZR5dlYCSUhwcD628pRllm7n+E+YTzJw=='): {'raw_names': ('package/./dist/index.js', 'package/dist/index.js'), 'target': 'package/dist/index.js', 'type': b'0', 'mode': 420, 'size': 6723, 'sha256': '47958f0349e5310272e1ed3b9a7e80c0369f88426b0df5e53e8049b613e89b4f'},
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


def inspect_archive(data, row, collect=False):
    """Validate before exposing a unique, relative, in-memory extraction plan."""
    require(len(data) <= MAX_ARCHIVE, 'Archive exceeds limit')
    actual = 'sha512-' + base64.b64encode(hashlib.sha512(data).digest()).decode()
    require(actual == row['integrity'], 'Archive integrity mismatch: ' + row['path'])
    key = (row['name'], row['version'], row['integrity'])
    root = FIXED_ARCHIVE_ROOTS.get(key, 'package')
    canonical(root)
    require('/' not in root, 'Unsupported archive root')
    metadata_path = root + '/package.json'
    alias = FIXED_PATH_ALIASES.get(key)
    if alias:
        canonical(alias['target'])
        require(len(alias['raw_names']) == 2 and len(set(alias['raw_names'])) == 2
                and alias['target'] in alias['raw_names'], 'Invalid pinned alias contract')
    alias_seen = set()
    raw_seen, files, directories = set(), set(), set()
    targets, plan = {}, {}
    total, package = 0, None
    with tarfile.open(fileobj=io.BytesIO(data), mode='r:gz') as archive:
        for member in archive:
            require(len(raw_seen) < MAX_ENTRIES, 'Too many archive entries')
            raw_name = member.name.rstrip('/') if member.isdir() else member.name
            require(raw_name not in raw_seen, 'Duplicate raw archive path')
            raw_seen.add(raw_name)
            known_alias = alias is not None and raw_name in alias['raw_names']
            if known_alias:
                require(member.type == alias['type'] == tarfile.REGTYPE
                        and member.mode == alias['mode'] and member.size == alias['size'],
                        'Pinned alias metadata mismatch')
                alias_seen.add(raw_name)
                name = canonical(alias['target'])
            else:
                name = canonical(raw_name)
            require(name == root or name.startswith(root + '/'), 'Archive prefix escape')
            require(member.type in (tarfile.REGTYPE, tarfile.AREGTYPE, tarfile.DIRTYPE)
                    and not member.sparse and not member.linkname, 'Archive special file/link forbidden')
            require(not member.mode & 0o6000, 'Archive set-id bits forbidden')
            duplicate = name in targets
            if duplicate:
                require(known_alias and targets[name] in alias['raw_names']
                        and targets[name] != raw_name, 'Duplicate archive path')
            else:
                targets[name] = raw_name
            ancestors = list(PurePosixPath(name).parents)[:-1]
            require(not any(str(parent) in files for parent in ancestors), 'Archive file/directory conflict')
            directories.update(str(parent) for parent in ancestors)
            if member.isfile():
                require(name not in directories, 'Archive file/directory conflict')
                require(name != root, 'Archive root must be a directory')
                files.add(name)
                total += member.size
                require(0 <= member.size and total <= MAX_UNPACKED, 'Expanded archive exceeds limit')
                stream = archive.extractfile(member)
                length, chunks = 0, []
                alias_hash = hashlib.sha256() if known_alias else None
                if name == metadata_path:
                    require(member.size < 1024 * 1024, 'Package metadata exceeds limit')
                while True:
                    chunk = stream.read(65536)
                    if not chunk:
                        break
                    length += len(chunk)
                    if collect or name == metadata_path:
                        chunks.append(chunk)
                    if alias_hash is not None:
                        alias_hash.update(chunk)
                require(length == member.size, 'Truncated archive file')
                if known_alias:
                    require(alias_hash.hexdigest() == alias['sha256'], 'Pinned alias payload mismatch')
                if name == metadata_path:
                    package = json.loads(b''.join(chunks))
                if collect and not duplicate:
                    relative = canonical(name[len(root) + 1:])
                    plan[relative] = {'path': relative, 'directory': False, 'mode': member.mode,
                                      'data': b''.join(chunks)}
            else:
                require(name not in files, 'Archive file/directory conflict')
                directories.add(name)
                if collect and name != root:
                    relative = canonical(name[len(root) + 1:])
                    plan[relative] = {'path': relative, 'directory': True, 'mode': member.mode}
    if alias:
        require(alias_seen == set(alias['raw_names']), 'Pinned alias pair missing')
    require(package is not None, 'Package metadata missing')
    require(package.get('name') == row['name'] and package.get('version') == row['version'], 'Package identity mismatch')
    return ({'files': len(files), 'unpackedBytes': total, 'coalescedAliasGroups': int(alias is not None)},
            tuple(plan.values()))


def verify_archive(data, row):
    return inspect_archive(data, row)[0]


def verified_archive_entries(data, row):
    return inspect_archive(data, row, collect=True)


def extract_verified_archive(data, row, target):
    """Extract only the verified plan into a new descriptor-anchored directory.

    The caller must exclusively control a private 0700 parent directory owned
    by this UID, with no concurrent same-UID or privileged writers. The direct
    parent mode and owner are checked; exclusivity is a caller precondition.
    Refuse platforms without no-follow directory-relative operations. Failures
    leave the new isolated directory for inspection; never recursively delete it.
    Identity/content checks apply at verification points, not as an ongoing
    security boundary against an arbitrary same-UID or privileged writer.
    """
    metadata, entries = verified_archive_entries(data, row)
    require(hasattr(os, 'O_NOFOLLOW') and hasattr(os, 'O_DIRECTORY')
            and all(fn in os.supports_dir_fd for fn in (os.open, os.mkdir, os.stat)),
            'Safe directory-relative extraction unavailable')
    target = Path(os.path.abspath(target))
    require(target.name and target != Path('/'), 'Invalid extraction destination')
    directory_flags = os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW
    identity = lambda st: (st.st_dev, st.st_ino)

    def open_absolute_directory(directory):
        fd = os.open('/', directory_flags)
        try:
            for component in directory.parts[1:]:
                next_fd = os.open(component, directory_flags, dir_fd=fd)
                os.close(fd)
                fd = next_fd
            return fd
        except BaseException:
            os.close(fd)
            raise

    expected_children = {'': set()}
    for entry in entries:
        parts = canonical(entry['path']).split('/')
        for index, part in enumerate(parts):
            parent = '/'.join(parts[:index])
            expected_children.setdefault(parent, set()).add(part)
            if entry['directory'] or index < len(parts) - 1:
                expected_children.setdefault('/'.join(parts[:index + 1]), set())

    parent_fd = open_absolute_directory(target.parent)
    root_fd = None
    created = {}
    written = []
    try:
        parent_status = os.fstat(parent_fd)
        require(stat.S_IMODE(parent_status.st_mode) == 0o700
                and hasattr(os, 'geteuid') and parent_status.st_uid == os.geteuid(),
                'Extraction requires an owned private 0700 parent')
        # mkdir is exclusive. No existing target, including an empty directory,
        # symlink or file, is reused.
        os.mkdir(target.name, 0o700, dir_fd=parent_fd)
        root_fd = os.open(target.name, directory_flags, dir_fd=parent_fd)
        root_identity = identity(os.fstat(root_fd))
        require(not os.listdir(root_fd), 'New extraction directory is not empty')
        require(identity(os.stat(target.name, dir_fd=parent_fd, follow_symlinks=False)) == root_identity,
                'Extraction root changed')

        def directory_fd(parts, create):
            fd = os.dup(root_fd)
            relative = []
            try:
                for component in parts:
                    relative.append(component)
                    key = '/'.join(relative)
                    if key not in created:
                        require(create, 'Unknown extraction directory')
                        os.mkdir(component, 0o700, dir_fd=fd)
                        child = os.open(component, directory_flags, dir_fd=fd)
                        try:
                            require(not os.listdir(child), 'New extraction directory is not empty')
                            child_identity = identity(os.fstat(child))
                            require(identity(os.stat(component, dir_fd=fd, follow_symlinks=False)) == child_identity,
                                    'Extraction directory changed')
                            created[key] = child_identity
                        except BaseException:
                            os.close(child)
                            raise
                    else:
                        child = os.open(component, directory_flags, dir_fd=fd)
                        if identity(os.fstat(child)) != created[key]:
                            os.close(child)
                            raise ValueError('Extraction directory changed')
                    os.close(fd)
                    fd = child
                return fd
            except BaseException:
                os.close(fd)
                raise

        for entry in entries:
            parts = canonical(entry['path']).split('/')
            if entry['directory']:
                fd = directory_fd(parts, True)
                os.close(fd)
                continue
            fd = directory_fd(parts[:-1], True)
            file_fd = None
            try:
                file_fd = os.open(parts[-1], os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_NOFOLLOW,
                                  0o755 if entry['mode'] & 0o111 else 0o644, dir_fd=fd)
                file_identity = identity(os.fstat(file_fd))
                payload = memoryview(entry['data'])
                while payload:
                    count = os.write(file_fd, payload)
                    require(count > 0, 'Incomplete extraction write')
                    payload = payload[count:]
                written.append((parts, file_identity, hashlib.sha256(entry['data']).hexdigest()))
            finally:
                if file_fd is not None:
                    os.close(file_fd)
                os.close(fd)

        require(set(created) == set(expected_children) - {''}, 'Extraction directory plan mismatch')
        require(set(os.listdir(root_fd)) == expected_children[''], 'Extraction contains unexpected entries')
        for key, expected in created.items():
            fd = directory_fd(key.split('/'), False)
            try:
                require(identity(os.fstat(fd)) == expected, 'Extraction directory changed')
                require(set(os.listdir(fd)) == expected_children[key], 'Extraction contains unexpected entries')
            finally:
                os.close(fd)
        for parts, expected, expected_hash in written:
            fd = directory_fd(parts[:-1], False)
            file_fd = None
            try:
                file_fd = os.open(parts[-1], os.O_RDONLY | os.O_NOFOLLOW, dir_fd=fd)
                status = os.fstat(file_fd)
                require(stat.S_ISREG(status.st_mode) and identity(status) == expected,
                        'Extracted file changed')
                actual_hash = hashlib.sha256()
                while True:
                    chunk = os.read(file_fd, 65536)
                    if not chunk:
                        break
                    actual_hash.update(chunk)
                require(actual_hash.hexdigest() == expected_hash, 'Extracted file digest changed')
            finally:
                if file_fd is not None:
                    os.close(file_fd)
                os.close(fd)
        final_fd = open_absolute_directory(target)
        try:
            require(identity(os.fstat(final_fd)) == root_identity, 'Extraction root changed')
        finally:
            os.close(final_fd)
        return metadata
    finally:
        if root_fd is not None:
            os.close(root_fd)
        os.close(parent_fd)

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
