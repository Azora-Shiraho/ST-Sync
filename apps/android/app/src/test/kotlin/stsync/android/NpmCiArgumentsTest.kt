package stsync.android

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class NpmCiArgumentsTest {
    @Test fun refreshesRegistryMetadataAndRetriesTransientFetchFailures() {
        val args = npmCiArguments("/cache/npm", "arm64", "https://registry.npmmirror.com", false)

        assertTrue(args.contains("--prefer-online"))
        assertTrue(args.contains("--fetch-retries=5"))
        assertTrue(args.contains("--replace-registry-host=always"))
        assertEquals("--registry=https://registry.npmmirror.com", args.first { it.startsWith("--registry=") })
        assertFalse(args.contains("--no-bin-links"))
    }

    @Test fun preservesOptionalNoBinLinksSetting() {
        assertTrue(npmCiArguments("/cache/npm", "x64", "https://registry.npmjs.org", true).contains("--no-bin-links"))
    }
}
