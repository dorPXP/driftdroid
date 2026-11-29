package com.driftdroid.android

import java.io.ByteArrayInputStream
import java.io.InputStream
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class SaveImportTest {
    /** The request code is all that survives if Android kills the app while the picker is open. */
    @Test
    fun requestCodeRemembersTheGameAndTheDirection() {
        for (game in SaveData.Game.values()) {
            for (import in listOf(true, false)) {
                assertEquals(SaveData.Request(import, game), SaveData.decodeRequest(SaveData.requestCode(import, game)))
            }
        }
    }

    @Test
    fun otherRequestCodesAreNotSaveRequests() {
        for (code in listOf(0, 1, 7, SaveData.REQUEST_CODE_BASE - 1, SaveData.REQUEST_CODE_BASE + 4)) {
            assertNull(SaveData.decodeRequest(code))
        }
    }

    @Test
    fun aHugeFileIsOnlyReadJustPastTheSaveSize() {
        var served = 0L
        val endless =
            object : InputStream() {
                override fun read(): Int {
                    served++
                    check(served < 20_000_000) { "read far past the save size" }
                    return 0
                }

                override fun read(b: ByteArray, off: Int, len: Int): Int {
                    served += len
                    check(served < 20_000_000) { "read far past the save size" }
                    return len
                }
            }
        assertEquals(SaveData.SAVE_BYTES + 1, SaveData.readPicked(endless).size)
    }

    @Test
    fun aSaveSizedFileIsReadWhole() {
        val bytes = ByteArray(SaveData.SAVE_BYTES) { (it % 251).toByte() }
        assertTrue(bytes.contentEquals(SaveData.readPicked(ByteArrayInputStream(bytes))))
    }

    @Test
    fun aTooBigFileIsNotReportedWithAMadeUpSize() {
        val problem = SaveData.validate(ByteArray(SaveData.SAVE_BYTES + 1))!!
        assertTrue(problem, problem.contains("bigger"))
    }
}
