package com.driftdroid.android

/**
 * One pinned, known-good Retro Rewind release, fetched straight from the same official
 * update.rwfc.net/cdn.update.rwfc.net infrastructure this app's own WFC payload URL already talks
 * to (see projects/mkwii/recomp.yml's retro_wfc_payload) - not a third-party mirror. Values
 * (archive URL, exact byte size, SHA-256) are the real 6.14.3 full archive as published by that
 * service (the installer writes the catalog's version over its version.txt);
 * every download is verified against ARCHIVE_BYTES/ARCHIVE_SHA256 before it's
 * accepted, so a corrupted or unexpectedly-changed download fails closed instead of silently
 * installing something else.
 *
 * This is the known-good FALLBACK release, used when the live release catalog can't be reached
 * (offline, or the service is down). The app normally discovers releases from that catalog
 * instead - see RetroRewindCatalog - and only what it can actually run is offered, decided by
 * [SUPPORTED_CODE_PUL_SHA256]. Bumping this means re-translating/re-validating our own
 * statically-recompiled Code.pul support (see generated/build_shards - re-translated for 6.14.3
 * in December 2026).
 */
internal object RetroRewindRelease {
    const val VERSION = "6.14.3"
    const val ARCHIVE_URL = "https://cdn.update.rwfc.net/RetroRewind/zip/6.14.3-full.zip"
    const val ARCHIVE_BYTES = 2056832123L
    const val ARCHIVE_SHA256 = "f4430cffb2ae0cb9cb46c4c707f72610fd4c6ac625b040ecb2be15d2e0887806"

    /**
     * The Binaries/Code.pul build(s) this app has native code for.
     *
     * The thing compatibility is actually decided on - see [RetroRewindCatalog]. Our Retro Rewind
     * support is a static, ahead-of-time recompilation of this exact file's game logic (see the
     * translator's retro_rewind build shards): a Code.pul that isn't in here has no translated
     * code on the device and would desync at runtime instead of failing cleanly, so it is rejected
     * before it can replace a working install, and an install still holding one is updated before
     * it is launched (see ModePickerActivity).
     *
     * Keying on this hash rather than on a version number is what lets version detection be
     * automatic: Retro Rewind releases that only change assets/tracks ship the same Code.pul (or
     * no Code.pul at all in their delta), so they are adopted with no app update at all.
     *
     * One build of the app carries the translated code of ONE Code.pul, so supporting a new one
     * replaces the entry here: re-translate against it (base game included - the translator says
     * so when the mod patches different base functions), then swap the hash. 6.13.0's Code.pul
     * also patches the base game in 69 places 6.12.8's did not, so 6.12.8 cannot run on this
     * build.
     *
     * 6.14.3 ("3a0549...") read from the live 6.14.3 archives on update.rwfc.net, 2026-12-21
     * (6.13.5 was "d68778...", 2026-11-08).
     */
    val SUPPORTED_CODE_PUL_SHA256 =
        setOf(
            "3a0549ddd042f7004c188d6a1c9919f2ed02a89832bf146d13910f544a0924ba", // 6.14.3
        )

    /**
     * Releases already known to change Code.pul, and to what. Lets the catalog judge them without
     * fetching their update archive first - 6.13.0's is 614MB, which is not something to download
     * just to answer "can this build run it?".
     */
    val KNOWN_CODE_PUL_SHA256 =
        mapOf(
            "6.12.8" to "88cd25ff08121f7c4ddb40538703f40c270f414f2dbc55a6b4b6767e62db7253",
            "6.13.0" to "7471e1d2f61c11ab0de6544728406ee1359a4eab736b2dc6a73b741f69e7b4a3",
            "6.13.3" to "58f4ac46afdeda4d57aacab361b381ccd95f08c3dbb2779e6e5760b48b1df036",
            "6.13.4" to "11f70007b093d5490ad6ad85868eff4d62b6d80f6ff321cd0c9dec2c59e1b640",
            "6.13.5" to "d68778e9e126ebd80d45fd4ad57882e269a4b99d121b066910ef04e0a9a4360d",
            "6.14.0" to "880e5286fc84338c56a72629857ee8b0ae417cb3c610422087dee88bb6818ebf",
            "6.14.3" to "3a0549ddd042f7004c188d6a1c9919f2ed02a89832bf146d13910f544a0924ba",
        )

    /** The build [VERSION] itself ships - the fallback when the network is unavailable and the
     * live catalog can't be consulted. */
    const val CODE_PUL_SHA256 = "3a0549ddd042f7004c188d6a1c9919f2ed02a89832bf146d13910f544a0924ba"
}
