package com.driftdroid.android

import org.junit.After
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/** A game pack made by DriftDroid Builder for a newer Retro Rewind decides which one can run. */
class RetroRewindPackGateTest {
    private val builtIn = RetroRewindRelease.CODE_PUL_SHA256
    private val future = "f".repeat(64)

    @After
    fun forgetPack() {
        RetroRewindCatalog.gamePackCodePulSha256 = null
    }

    @Test
    fun withoutAPackOnlyTheBuiltInReleaseRuns() {
        assertTrue(RetroRewindCatalog.isSupportedCodePul(builtIn))
        assertFalse(RetroRewindCatalog.isSupportedCodePul(future))
        assertFalse(RetroRewindCatalog.isSupportedCodePul(null))
    }

    @Test
    fun aPackForANewReleaseReplacesTheBuiltInOne() {
        RetroRewindCatalog.gamePackCodePulSha256 = future
        assertTrue(RetroRewindCatalog.isSupportedCodePul(future))
        assertTrue(RetroRewindCatalog.isSupportedCodePul(future.uppercase()))
        assertFalse(RetroRewindCatalog.isSupportedCodePul(builtIn))
    }
}
