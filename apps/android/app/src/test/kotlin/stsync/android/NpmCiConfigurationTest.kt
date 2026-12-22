package stsync.android

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class NpmCiConfigurationTest {
    @Test fun resolvesTaskRegistryThenPreferredThenOfficial() {
        assertEquals(
            "https://mirrors.cloud.tencent.com/npm/",
            resolveNpmRegistry(" https://mirrors.cloud.tencent.com/npm/ ", "https://registry.npmmirror.com"),
        )
        assertEquals(
            "https://registry.npmmirror.com",
            resolveNpmRegistry("", " https://registry.npmmirror.com "),
        )
        assertEquals(
            "https://registry.npmjs.org",
            resolveNpmRegistry("", ""),
        )
    }

    @Test fun buildsResilientNpmCiArguments() {
        val args = npmCiArguments("/cache/npm", "arm64", "https://registry.npmmirror.com", false)

        assertTrue(args.contains("--prefer-offline"))
        assertTrue(args.contains("--no-update-notifier"))
        assertTrue(args.contains("--replace-registry-host=always"))
        assertTrue(args.contains("--fetch-retries=5"))
        assertTrue(args.contains("--fetch-retry-mintimeout=2000"))
        assertTrue(args.contains("--fetch-retry-maxtimeout=15000"))
        assertTrue(args.contains("--fetch-timeout=30000"))
        assertTrue(args.contains("--maxsockets=8"))
        assertEquals("--registry=https://registry.npmmirror.com", args.first { it.startsWith("--registry=") })
        assertFalse(args.contains("--no-bin-links"))
        assertFalse(args.contains("--prefer-online"))
    }

    @Test fun preservesNoBinLinksFlagWhenRequested() {
        val args = npmCiArguments("/cache/npm", "x64", "https://registry.npmjs.org", true)
        assertTrue(args.contains("--no-bin-links"))
    }

    @Test fun buildsProxyConfigAndRunnerScriptWithIpv4First() {
        val proxy = buildProxyConfigFromHostPort("127.0.0.1", 7890, arrayOf("localhost", "127.0.0.1"))
        assertEquals("http://127.0.0.1:7890", proxy.httpProxy)
        assertEquals("http://127.0.0.1:7890", proxy.httpsProxy)
        assertEquals("localhost,127.0.0.1", proxy.noProxy)

        val ipv6Proxy = buildProxyConfigFromHostPort("::1", 7890)
        assertEquals("http://[::1]:7890", ipv6Proxy.httpProxy)

        val invalidProxy = buildProxyConfigFromHostPort("", 7890)
        assertEquals("", invalidProxy.httpProxy)

        val script = buildNpmRunnerScript(
            npmHomePath = "/cache/npm-home",
            npmTmpPath = "/cache/npm-tmp",
            npmCachePath = "/cache/npm-cache",
            npmCliPath = "/files/npm/runtime/bin/npm-cli.js",
            npmArgsPath = "/files/setup/npm-args.json",
            proxy = proxy,
        )
        assertTrue(script.contains("dns.setDefaultResultOrder('ipv4first')"))
        assertTrue(script.contains("setDefaultAutoSelectFamilyAttemptTimeout(1000)"))
        assertTrue(script.contains("process.env.HTTP_PROXY=\"http://127.0.0.1:7890\""))
        assertTrue(script.contains("process.env.HTTPS_PROXY=\"http://127.0.0.1:7890\""))
        assertTrue(script.contains("process.env.NO_PROXY=\"localhost,127.0.0.1\""))
        assertFalse(script.contains("npm_config_tmp"))
    }

    @Test fun formatsTimeoutHintWithoutSelfReferentialMirrorSuggestion() {
        val mirrorHint = formatNpmTimeoutHint("https://registry.npmmirror.com")
        assertTrue(mirrorHint.contains("mirrors.cloud.tencent.com/npm/"))
        assertFalse(mirrorHint.contains("如 https://registry.npmmirror.com"))

        val officialHint = formatNpmTimeoutHint("https://registry.npmjs.org")
        assertTrue(officialHint.contains("https://registry.npmmirror.com"))
    }
}
