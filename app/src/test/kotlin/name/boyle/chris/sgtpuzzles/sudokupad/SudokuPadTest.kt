package name.boyle.chris.sgtpuzzles.sudokupad

import name.boyle.chris.sgtpuzzles.sudokupad.SudokuPadLink.Data
import name.boyle.chris.sgtpuzzles.sudokupad.SudokuPadLink.Listed
import name.boyle.chris.sgtpuzzles.sudokupad.SudokuPadLink.Name
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class SudokuPadTest {
    private val data = "sclN4IgxgpgNlDKCWAvCIBcA2ALAGhAWwgBcBDAE2JLVEPkKhVRABU+/8A=="

    private fun puzzle(id: String, title: String = id, vararg rules: String) =
        SudokuPadPuzzle(id, title, rules = rules.toList())

    private val puzzles = listOf(
        puzzle("A", "Snow Drift", "Renban lines", "Killer cages").copy(
            author = "Someone", difficulty = 2, rating = 90, timesSolved = 10, date = "2026-01-02",
            rulesKnown = SudokuPadPuzzle.RulesKnown.ALL),
        puzzle("B", "Harbour", "Renban lines").copy(
            difficulty = 5, rating = 99, timesSolved = 5, date = "2025-01-02",
            videoUrl = "https://www.youtube.com/watch?v=abcDEF-_123"),
        puzzle("C", "Attic").copy(timesSolved = 500)
    )

    private fun ids(filter: SudokuPadFilter, progress: Map<String, Progress> = mapOf()) =
        filter.apply(puzzles) { progress[it] ?: Progress.NEW }.joinToString("") { it.id }

    private fun find(text: String) = SudokuPadLink.find(text, puzzles)

    @Test
    fun findsNamesInLinks() {
        assertEquals(Name("itgu8dpcrb"), find("https://sudokupad.app/itgu8dpcrb"))
        assertEquals(Name("itgu8dpcrb"), find("http://sudokupad.app/itgu8dpcrb/"))
        assertEquals(Name("itgu8dpcrb"), find("https://sudokupad.app/itgu8dpcrb?setting-nogrid=1"))
        assertEquals(Name("itgu8dpcrb"), find("Try this (https://sudokupad.app/itgu8dpcrb)."))
        assertEquals(Name("someone/a-puzzle"), find("See https://beta.sudokupad.app/someone/a-puzzle\nfun!"))
        assertEquals(Name("jDhRt8"), find("https://app.crackingthecryptic.com/sudoku/jDhRt8"))
        assertEquals(Name("jDhRt8"), find("https://sudokupad.app/sudoku/?puzzleid=jDhRt8&x=1"))
    }

    @Test
    fun findsDataInLinks() {
        assertEquals(Data(data), find("https://sudokupad.app/$data"))
        assertEquals(Data(data), find("https://sudokupad.app/" + data.replace("/", "%2F").replace("+", "%2B")))
        assertEquals(Data(data), find("https://sudokupad.app/sudoku/?puzzleid=$data"))
        assertEquals(Data(data), find(" $data\n"))
    }

    @Test
    fun findsPuzzlesByVideo() {
        assertEquals(Listed("B"), find("https://youtu.be/abcDEF-_123?si=xyz"))
        assertEquals(Listed("B"), find("https://www.youtube.com/watch?app=desktop&v=abcDEF-_123"))
        assertNull(find("https://youtu.be/zzzzzzzzzzz"))
    }

    @Test
    fun ignoresOtherText() {
        for (s in listOf("", "renban", "https://example.com/abc", "https://sudokupad.app/",
            "https://sudokupad.app/%zz", "https://sudokupad.app/../etc", "scl", "https://notsudokupad.app.example/abc",
            "https://sudokupad.app/<script>"))
            assertNull(s, find(s))
    }

    @Test
    fun idsAreSafeAsFileNames() {
        assertTrue(SudokuPadLibrary.isSafeId("link-some-one-12ab"))
        for (s in listOf("", "..", "a/b", "a.b", "a\\b")) assertFalse(s, SudokuPadLibrary.isSafeId(s))
    }

    @Test
    fun findsTitlesInTheStatusBar() {
        assertEquals("A [B] by C", SudokuPadLibrary.titleInStatus("[Digits] A [B] by C"))
        assertEquals("A by C", SudokuPadLibrary.titleInStatus("Good so far. [Corner marks] A by C"))
        assertNull(SudokuPadLibrary.titleInStatus("COMPLETED! Well done! A by C"))
    }

    @Test
    fun readsTheIndex() {
        val p = SudokuPadLibrary.parseLine(
            "000WG4\tHappy\tSungori\t2026-12-07\t2\t0\t92\t47\t1\tKiller cages;Kropki dots\thttps://x/\t2443\tMark")
        assertNotNull(p)
        assertEquals(listOf("Killer cages", "Kropki dots"), p!!.rules)
        assertEquals(SudokuPadPuzzle.RulesKnown.SOME, p.rulesKnown)
        assertEquals(2443, p.videoSeconds)
        val bare = SudokuPadLibrary.parseLine("x\tTitle\t\t\t\t0\t\t\t2\t\t\t\t")!!
        assertNull(bare.difficulty)
        assertNull(bare.videoSeconds)
        assertEquals(listOf<String>(), bare.rules)
        assertNull(SudokuPadLibrary.parseLine("../x\tTitle\t\t\t\t0\t\t\t2\t\t\t\t"))
        assertNull(SudokuPadLibrary.parseLine("x\tTitle"))
    }

    @Test
    fun filters() {
        assertEquals("CAB", ids(SudokuPadFilter()))
        assertEquals("AB", ids(SudokuPadFilter(rules = setOf("Renban lines"))))
        assertEquals("A", ids(SudokuPadFilter(rules = setOf("Renban lines", "Killer cages"))))
        assertEquals("B", ids(SudokuPadFilter(difficulties = setOf(4, 5))))
        assertEquals("A", ids(SudokuPadFilter(checkable = true)))
        assertEquals("B", ids(SudokuPadFilter(video = true)))
        assertEquals("A", ids(SudokuPadFilter(text = "RENBAN someone")))
        assertEquals("CB", ids(SudokuPadFilter(progress = Progress.NEW), mapOf("A" to Progress.SOLVED)))
        // The list stays as it was while a link is in the box
        assertEquals("CAB", ids(SudokuPadFilter(text = "https://sudokupad.app/abc")))
    }

    @Test
    fun sorts() {
        fun by(sort: SudokuPadFilter.Sort) = ids(SudokuPadFilter(sort = sort))
        assertEquals("BAC", by(SudokuPadFilter.Sort.RATING))
        assertEquals("ABC", by(SudokuPadFilter.Sort.NEWEST))
        assertEquals("ABC", by(SudokuPadFilter.Sort.EASIEST))
        assertEquals("BAC", by(SudokuPadFilter.Sort.HARDEST))
        assertEquals("CBA", by(SudokuPadFilter.Sort.TITLE))
    }
}
