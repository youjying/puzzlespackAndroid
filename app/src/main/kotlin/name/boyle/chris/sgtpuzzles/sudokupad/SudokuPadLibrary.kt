package name.boyle.chris.sgtpuzzles.sudokupad

import android.content.Context
import android.content.SharedPreferences
import androidx.core.content.edit
import java.io.File
import java.io.FileNotFoundException
import java.io.IOException
import java.net.HttpURLConnection
import java.net.URL
import java.net.URLDecoder
import java.security.MessageDigest

/** A puzzle that can be chosen from the list. */
data class SudokuPadPuzzle(
    val id: String,
    val title: String,
    val author: String = "",
    /** YYYY-MM-DD, or empty */
    val date: String = "",
    /** 1 to 5, or null if nobody has said */
    val difficulty: Int? = null,
    /** Difficulty is only what the author expected, not what solvers said */
    val difficultyIsEstimate: Boolean = false,
    /** Per cent */
    val rating: Int? = null,
    val timesSolved: Int = 0,
    val rulesKnown: RulesKnown = RulesKnown.NONE,
    val rules: List<String> = listOf(),
    val videoUrl: String = "",
    val videoSeconds: Int? = null,
    val videoSolver: String = ""
) {
    /** How well our own checker understands the rules. */
    enum class RulesKnown { NONE, SOME, ALL }

    val isFromLink get() = id.startsWith(LINK_PREFIX)

    companion object {
        const val LINK_PREFIX = "link-"
    }
}

enum class Progress { NEW, STARTED, SOLVED }

/**
 * The puzzles that we know of, and how far the user has got with each.
 *
 * There are two sources. The list in assets/sudokupad is made by ci/android.ps1 in the desktop
 * repository from data that isn't ours to publish, so it is only in private debug builds and may be
 * missing. The others are puzzles that the user has opened from links, which we keep.
 *
 * A game's description is the puzzle's data, so a hash of that identifies a puzzle in a saved game.
 */
class SudokuPadLibrary(private val context: Context) {
    private val prefs: SharedPreferences =
        context.getSharedPreferences("sudokupad", Context.MODE_PRIVATE)
    private val dir = File(context.filesDir, "sudokupad")

    /** All puzzles, with those from links first. This reads files, so not for the main thread. */
    fun puzzles(): List<SudokuPadPuzzle> = linkedPuzzles() + listedPuzzles(context)

    private fun linkedPuzzles(): List<SudokuPadPuzzle> =
        (prefs.getStringSet(LINKS, null) ?: setOf()).sorted().map {
            SudokuPadPuzzle(it, prefs.getString(TITLE + it, null) ?: it.removePrefix(SudokuPadPuzzle.LINK_PREFIX))
        }

    fun progress(id: String): Progress = when (prefs.getString(PROGRESS + id, null)) {
        "solved" -> Progress.SOLVED
        "started" -> Progress.STARTED
        else -> Progress.NEW
    }

    @Throws(IOException::class)
    fun payload(id: String): String {
        require(isSafeId(id)) { "Bad puzzle ID" }
        val linked = File(dir, "$id.txt")
        return if (linked.exists()) linked.readText()
        else context.assets.open("$ASSETS/p/$id").bufferedReader().use { it.readText() }
    }

    /** The user's last saved position in this puzzle, if any. */
    fun savedGame(id: String): String? {
        require(isSafeId(id)) { "Bad puzzle ID" }
        return try {
            File(dir, "$id.sav").readText()
        } catch (_: FileNotFoundException) {
            null
        }
    }

    /** Note that a puzzle is being opened, so that [recordProgress] will know it. */
    fun opening(id: String, payload: String) {
        prefs.edit { putString(HASH + hash(payload), id) }
    }

    private fun idOf(saved: String): String? =
        DESC.find(saved)?.let { prefs.getString(HASH + hash(it.groupValues[1]), null) }

    /** Whether a saved game is of one of our puzzles, not one that was generated. */
    fun isOurs(saved: String) = idOf(saved) != null

    /** Keep the state of a game, if it is one of our puzzles and not one that was generated. */
    fun recordProgress(saved: String, solved: Boolean, title: String?) {
        val id = idOf(saved) ?: return
        val untouched = saved.contains("NSTATES :1:1\n")
        try {
            dir.mkdirs()
            val temp = File(dir, "$id.tmp")
            temp.writeText(saved)
            if (!temp.renameTo(File(dir, "$id.sav"))) return
        } catch (_: IOException) {
            return  // the ordinary saved game is still there
        }
        prefs.edit {
            if (solved) putString(PROGRESS + id, "solved")
            else if (!untouched && progress(id) == Progress.NEW) putString(PROGRESS + id, "started")
            if (title != null && id.startsWith(SudokuPadPuzzle.LINK_PREFIX))
                putString(TITLE + id, title)
        }
    }

    /** Forget the position in a puzzle, so that it starts afresh. */
    fun forgetProgress(id: String) {
        require(isSafeId(id)) { "Bad puzzle ID" }
        File(dir, "$id.sav").delete()
        prefs.edit { remove(PROGRESS + id) }
    }

    /** Remove a puzzle that came from a link. */
    fun forgetLink(id: String) {
        forgetProgress(id)
        File(dir, "$id.txt").delete()
        prefs.edit {
            putStringSet(LINKS, (prefs.getStringSet(LINKS, null) ?: setOf()) - id)
            remove(TITLE + id)
        }
    }

    /** Fetch the puzzle that a link is to, if we don't have it, and return its ID. */
    @Throws(IOException::class)
    fun fetch(link: SudokuPadLink): String {
        val payload: String
        val id: String
        when (link) {
            is SudokuPadLink.Listed -> return link.id
            is SudokuPadLink.Data -> {
                payload = link.payload
                id = SudokuPadPuzzle.LINK_PREFIX + hash(payload)
            }
            is SudokuPadLink.Name -> {
                id = SudokuPadPuzzle.LINK_PREFIX + link.name.replace(Regex("[^A-Za-z0-9_-]"), "-") +
                        "-" + hash(link.name).take(6)
                if (File(dir, "$id.txt").exists()) return id
                payload = download(link.name)
            }
        }
        if (!isPuzzleData(payload)) throw IOException("There is no puzzle at that link")
        if (payload.length > MAX_PAYLOAD) throw IOException("That puzzle is too big")
        dir.mkdirs()
        File(dir, "$id.txt").writeText(payload)
        prefs.edit { putStringSet(LINKS, (prefs.getStringSet(LINKS, null) ?: setOf()) + id) }
        return id
    }

    private fun download(name: String): String {
        val connection = URL("https://$HOST/api/puzzle/$name").openConnection() as HttpURLConnection
        try {
            connection.connectTimeout = 15000
            connection.readTimeout = 15000
            if (connection.responseCode != 200)
                throw IOException(
                    if (connection.responseCode == 404) "There is no puzzle at that link"
                    else "$HOST said error ${connection.responseCode}"
                )
            val buffer = CharArray(MAX_PAYLOAD + 1)
            var length = 0
            connection.inputStream.bufferedReader().use {
                while (length < buffer.size) {
                    val n = it.read(buffer, length, buffer.size - length)
                    if (n < 0) break
                    length += n
                }
            }
            return String(buffer, 0, length).trim()
        } finally {
            connection.disconnect()
        }
    }

    companion object {
        private const val ASSETS = "sudokupad"
        private const val HOST = "sudokupad.app"
        private const val LINKS = "links"
        private const val TITLE = "title_"
        private const val PROGRESS = "progress_"
        private const val HASH = "hash_"

        /** Most are under 10 kB, and the largest known is 136 kB. */
        private const val MAX_PAYLOAD = 1000000

        private val DESC = Regex("""(?m)^DESC *:\d+:(.*)$""")
        private val STATUS_TITLE =
            Regex("""^(?:Good so far\. |Something is wrong\. )?\[[^]]*] (.+)$""")

        /**
         * The title and author in the game's status bar, or null if it has something else. Only
         * the game itself can read them out of the puzzle's data.
         */
        internal fun titleInStatus(status: String) = STATUS_TITLE.find(status)?.groupValues?.get(1)

        @Volatile
        private var listed: List<SudokuPadPuzzle>? = null

        private fun listedPuzzles(context: Context): List<SudokuPadPuzzle> =
            listed ?: try {
                context.assets.open("$ASSETS/index.tsv").bufferedReader()
                    .useLines { lines -> lines.mapNotNull(::parseLine).toList() }
            } catch (_: IOException) {
                listOf()  // not a private build
            }.also { listed = it }

        internal fun parseLine(line: String): SudokuPadPuzzle? {
            val f = line.split('\t')
            if (f.size < 13 || !isSafeId(f[0])) return null
            return SudokuPadPuzzle(
                id = f[0],
                title = f[1],
                author = f[2],
                date = f[3],
                difficulty = f[4].toIntOrNull(),
                difficultyIsEstimate = f[5] == "1",
                rating = f[6].toIntOrNull(),
                timesSolved = f[7].toIntOrNull() ?: 0,
                rulesKnown = when (f[8]) {
                    "2" -> SudokuPadPuzzle.RulesKnown.ALL
                    "1" -> SudokuPadPuzzle.RulesKnown.SOME
                    else -> SudokuPadPuzzle.RulesKnown.NONE
                },
                rules = f[9].split(';').filter { it.isNotEmpty() },
                videoUrl = f[10],
                videoSeconds = f[11].toIntOrNull(),
                videoSolver = f[12]
            )
        }

        internal fun isSafeId(id: String) = Regex("[A-Za-z0-9_-]{1,120}").matches(id)

        internal fun isPuzzleData(s: String) = Regex("(scl|ctc|fpuz)[!-~]{20,}").matches(s)

        internal fun hash(s: String): String =
            MessageDigest.getInstance("SHA-1").digest(s.toByteArray()).take(8)
                .joinToString("") { "%02x".format(it) }
    }
}

/** What a link, or other text that the user gave us, leads to. */
sealed class SudokuPadLink {
    /** A puzzle in the list, found by its video */
    data class Listed(val id: String) : SudokuPadLink()

    /** The puzzle's own data */
    data class Data(val payload: String) : SudokuPadLink()

    /** The site's name for a puzzle, which may contain slashes */
    data class Name(val name: String) : SudokuPadLink()

    companion object {
        private val LINK = Regex(
            """https?://(?:www\.|beta\.|alpha\.)?(?:sudokupad\.app|app\.crackingthecryptic\.com)/(\S+)""",
            RegexOption.IGNORE_CASE
        )
        private val VIDEO =
            Regex("""(?:youtu\.be/|youtube\.com/(?:watch\?(?:\S*&)?v=|live/|shorts/))([\w-]{11})""")
        private val NAME = Regex("[A-Za-z0-9_-]+(/[A-Za-z0-9_-]+)*")

        /** The puzzle that some text has a link to, or null if none. */
        fun find(text: String, puzzles: List<SudokuPadPuzzle>): SudokuPadLink? {
            LINK.find(text)?.let { match -> fromPath(match.groupValues[1])?.let { return it } }
            VIDEO.find(text)?.let { match ->
                val video = match.groupValues[1]
                puzzles.find { it.videoUrl.endsWith(video) }?.let { return Listed(it.id) }
            }
            return text.trim().takeIf(SudokuPadLibrary::isPuzzleData)?.let(::Data)
        }

        private fun fromPath(path: String): SudokuPadLink? {
            // Data can contain any of these characters except '?', which starts the site's settings
            val old = Regex("""[?&]puzzleid=([^&#]+)""").find(path)?.groupValues?.get(1)
            val end = (old ?: path.substringBefore('?')).removePrefix("sudoku/")
            val decoded = try {
                // '+' is a character of the data here, not a space
                URLDecoder.decode(end.replace("+", "%2B"), "UTF-8")
            } catch (_: IllegalArgumentException) {
                return null
            }
            if (SudokuPadLibrary.isPuzzleData(decoded)) return Data(decoded)
            val name = decoded.substringBefore('#').trim('/').trimEnd('.', ',', ')', ';')
            return if (NAME.matches(name) && name.length <= 200) Name(name) else null
        }
    }
}
