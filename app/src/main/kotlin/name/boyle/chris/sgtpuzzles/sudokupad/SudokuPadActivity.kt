package name.boyle.chris.sgtpuzzles.sudokupad

import android.content.ActivityNotFoundException
import android.content.Context
import android.content.Intent
import android.net.Uri
import android.os.Bundle
import android.widget.Toast
import androidx.activity.compose.setContent
import androidx.compose.foundation.ExperimentalFoundationApi
import androidx.compose.foundation.combinedClickable
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.isSystemInDarkTheme
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.imePadding
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.lazy.rememberLazyListState
import androidx.compose.foundation.rememberScrollState
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Checkbox
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.FilterChip
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Scaffold
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.material3.TopAppBar
import androidx.compose.material3.darkColorScheme
import androidx.compose.material3.lightColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.SideEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.painterResource
import androidx.compose.ui.res.pluralStringResource
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.core.content.edit
import androidx.core.net.toUri
import androidx.core.view.WindowCompat
import name.boyle.chris.sgtpuzzles.GamePlay
import name.boyle.chris.sgtpuzzles.NightModeHelper.ActivityWithNightMode
import name.boyle.chris.sgtpuzzles.R
import name.boyle.chris.sgtpuzzles.backend.SUDOKUPAD
import name.boyle.chris.sgtpuzzles.config.PrefsConstants
import java.io.IOException
import java.util.concurrent.Executors

/** Lists SudokuPad puzzles to choose from, and opens links to others. */
class SudokuPadActivity : ActivityWithNightMode() {
    private lateinit var library: SudokuPadLibrary
    private val executor = Executors.newSingleThreadExecutor()

    private var puzzles by mutableStateOf<List<SudokuPadPuzzle>?>(null)
    private var progress by mutableStateOf<Map<String, Progress>>(mapOf())
    private var fetching by mutableStateOf(false)
    private var canContinue by mutableStateOf(false)

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        library = SudokuPadLibrary(this)
        setContent {
            val dark = isSystemInDarkTheme()
            SideEffect {
                // The theme is a dark one, so the system's icons would be white on white by day
                with(WindowCompat.getInsetsController(window, window.decorView)) {
                    isAppearanceLightStatusBars = !dark
                    isAppearanceLightNavigationBars = !dark
                }
            }
            MaterialTheme(if (dark) darkColorScheme() else lightColorScheme()) {
                Screen()
            }
        }
        reload(if (savedInstanceState == null) textOf(intent) else null)
    }

    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        textOf(intent)?.let { reload(it) }
    }

    override fun onResume() {
        super.onResume()
        canContinue = with(getSharedPreferences(PrefsConstants.STATE_PREFS_NAME, MODE_PRIVATE)) {
            contains(PrefsConstants.SAVED_GAME_PREFIX + SUDOKUPAD)
                    && !getBoolean(PrefsConstants.SAVED_COMPLETED_PREFIX + SUDOKUPAD, false)
        }
        if (puzzles != null) reload(null)
    }

    override fun onDestroy() {
        executor.shutdownNow()
        super.onDestroy()
    }

    /** The text of a link that was opened with, or shared to, this app. */
    private fun textOf(intent: Intent): String? =
        // Not again when brought back from the recent apps list
        if (intent.flags and Intent.FLAG_ACTIVITY_LAUNCHED_FROM_HISTORY != 0) null
        else when (intent.action) {
            Intent.ACTION_VIEW -> intent.dataString
            Intent.ACTION_SEND -> intent.getStringExtra(Intent.EXTRA_TEXT)
            else -> null
        }

    /** Read the list, and then open what some text has a link to, if any. */
    private fun reload(thenOpen: String?) {
        executor.execute {
            val read = library.puzzles()
            val states = read.associate { it.id to library.progress(it.id) }
            runOnUiThread {
                puzzles = read
                progress = states
                thenOpen?.let {
                    val link = SudokuPadLink.find(it, read)
                    if (link != null) open(link) else toast(getString(R.string.sudokupad_no_link))
                }
            }
        }
    }

    private fun open(link: SudokuPadLink) {
        if (fetching) return
        fetching = true
        executor.execute {
            val (id, error) = try {
                library.fetch(link) to null
            } catch (e: IOException) {
                null to (e.message ?: e.toString())
            }
            runOnUiThread {
                fetching = false
                if (isFinishing || isDestroyed) return@runOnUiThread
                if (id != null) open(id)
                else toast(getString(R.string.sudokupad_cannot_open, error))
            }
        }
    }

    private fun open(id: String) {
        startActivity(Intent(this, GamePlay::class.java).putExtra(GamePlay.SUDOKUPAD_ID, id))
    }

    private fun play(params: String?) {
        startActivity(
            Intent(this, GamePlay::class.java).setData(
                Uri.fromParts(
                    GamePlay.OUR_SCHEME, "$SUDOKUPAD${params?.let { ":$it" } ?: ""}", null
                )
            )
        )
    }

    private fun toast(message: String) =
        Toast.makeText(this, message, Toast.LENGTH_LONG).show()

    @OptIn(ExperimentalMaterial3Api::class)
    @Composable
    private fun Screen() {
        val context = LocalContext.current
        var filter by remember { mutableStateOf(SudokuPadFilter.load(context)) }
        fun change(new: SudokuPadFilter) {
            filter = new
            new.save(context)
        }
        var details by remember { mutableStateOf<SudokuPadPuzzle?>(null) }
        val all = puzzles
        val shown = remember(all, progress, filter) {
            filter.apply(all ?: listOf()) { progress[it] ?: Progress.NEW }
        }
        val listState = rememberLazyListState()
        // Back to the top when the filter changes, but not when we return from a puzzle
        var lastFilter by remember { mutableStateOf(filter) }
        LaunchedEffect(filter) {
            if (filter != lastFilter) listState.scrollToItem(0)
            lastFilter = filter
        }
        Scaffold(
            modifier = Modifier.fillMaxSize(),
            topBar = {
                TopAppBar(
                    title = { Text(stringResource(R.string.sudokupad_puzzles)) },
                    navigationIcon = {
                        IconButton(onClick = { finish() }) {
                            Text("\u2190", style = MaterialTheme.typography.titleLarge)
                        }
                    }
                )
            }
        ) { padding ->
            Column(Modifier.padding(padding).imePadding().fillMaxSize()) {
                SearchBox(filter) { change(it) }
                val link = remember(filter.text, all) { SudokuPadLink.find(filter.text, all ?: listOf()) }
                Row(
                    Modifier.padding(horizontal = 12.dp),
                    horizontalArrangement = Arrangement.spacedBy(8.dp),
                    verticalAlignment = Alignment.CenterVertically
                ) {
                    if (link != null) {
                        OutlinedButton(onClick = { change(filter.copy(text = "")); open(link) }) {
                            Text(stringResource(R.string.sudokupad_open_link))
                        }
                    } else {
                        if (canContinue) OutlinedButton(onClick = { play(null) }) {
                            Text(stringResource(R.string.sudokupad_continue))
                        }
                        OutlinedButton(onClick = { play("") }) {
                            Text(stringResource(R.string.sudokupad_generate))
                        }
                    }
                    if (fetching || all == null) CircularProgressIndicator(Modifier.padding(4.dp))
                }
                Filters(filter, all ?: listOf()) { change(it) }
                if (all != null) Text(
                    if (all.isEmpty()) stringResource(R.string.sudokupad_empty)
                    else pluralStringResource(R.plurals.sudokupad_count, shown.size, shown.size),
                    Modifier.padding(horizontal = 16.dp, vertical = 4.dp),
                    style = MaterialTheme.typography.labelMedium
                )
                LazyColumn(state = listState, modifier = Modifier.fillMaxSize()) {
                    items(shown, key = { it.id }) {
                        PuzzleRow(it, progress[it.id] ?: Progress.NEW,
                            onOpen = { open(it.id) }, onDetails = { details = it })
                        HorizontalDivider()
                    }
                }
            }
        }
        details?.let { puzzle ->
            Details(puzzle, progress[puzzle.id] ?: Progress.NEW) { details = null }
        }
    }

    @Composable
    private fun Details(puzzle: SudokuPadPuzzle, state: Progress, onDismiss: () -> Unit) {
        AlertDialog(
            onDismissRequest = onDismiss,
            title = { Text(puzzle.title) },
            text = {
                Column {
                    Summary(puzzle)
                    if (puzzle.videoUrl.isNotEmpty()) TextButton(onClick = {
                        try {
                            startActivity(Intent(Intent.ACTION_VIEW, puzzle.videoUrl.toUri()))
                        } catch (_: ActivityNotFoundException) {
                            toast(puzzle.videoUrl)
                        }
                    }) { Text(stringResource(R.string.sudokupad_watch, videoLength(puzzle))) }
                    if (state != Progress.NEW) TextButton(onClick = {
                        library.forgetProgress(puzzle.id)
                        reload(null)
                        onDismiss()
                    }) { Text(stringResource(R.string.sudokupad_forget_progress)) }
                    if (puzzle.isFromLink) TextButton(onClick = {
                        library.forgetLink(puzzle.id)
                        reload(null)
                        onDismiss()
                    }) { Text(stringResource(R.string.sudokupad_forget_link)) }
                }
            },
            confirmButton = {
                TextButton(onClick = { onDismiss(); open(puzzle.id) }) {
                    Text(stringResource(R.string.sudokupad_play))
                }
            },
            dismissButton = {
                TextButton(onClick = onDismiss) { Text(stringResource(android.R.string.cancel)) }
            }
        )
    }
}

@Composable
private fun SearchBox(filter: SudokuPadFilter, onChange: (SudokuPadFilter) -> Unit) {
    OutlinedTextField(
        value = filter.text,
        onValueChange = { onChange(filter.copy(text = it)) },
        label = { Text(stringResource(R.string.sudokupad_search)) },
        singleLine = true,
        trailingIcon = {
            if (filter.text.isNotEmpty()) IconButton(onClick = { onChange(filter.copy(text = "")) }) {
                Text("\u2715")
            }
        },
        modifier = Modifier.fillMaxWidth().padding(horizontal = 12.dp, vertical = 4.dp)
    )
}

/** A chip that opens a menu. */
@Composable
private fun MenuChip(label: String, selected: Boolean, items: @Composable (close: () -> Unit) -> Unit) {
    var open by remember { mutableStateOf(false) }
    Box {
        FilterChip(selected, onClick = { open = true }, label = { Text("$label \u25BE") })
        DropdownMenu(expanded = open, onDismissRequest = { open = false }) {
            items { open = false }
        }
    }
}

@Composable
private fun Filters(
    filter: SudokuPadFilter, puzzles: List<SudokuPadPuzzle>, onChange: (SudokuPadFilter) -> Unit
) {
    var choosingRules by remember { mutableStateOf(false) }
    Row(
        Modifier.horizontalScroll(rememberScrollState()).padding(horizontal = 12.dp),
        horizontalArrangement = Arrangement.spacedBy(8.dp)
    ) {
        FilterChip(
            filter.rules.isNotEmpty(),
            onClick = { choosingRules = true },
            label = {
                Text(when (filter.rules.size) {
                    0 -> stringResource(R.string.sudokupad_rules)
                    1 -> filter.rules.first()
                    else -> stringResource(R.string.sudokupad_rules) + ": " + filter.rules.size
                } + " \u25BE")
            }
        )
        MenuChip(stringResource(filter.sort.label), false) { close ->
            SudokuPadFilter.Sort.entries.forEach {
                DropdownMenuItem(
                    text = { Text(stringResource(it.label)) },
                    onClick = { onChange(filter.copy(sort = it)); close() })
            }
        }
        MenuChip(
            stringResource(R.string.sudokupad_difficulty) +
                    if (filter.difficulties.isEmpty()) "" else ": " + filter.difficulties.sorted().joinToString(),
            filter.difficulties.isNotEmpty()
        ) {
            (1..5).forEach {
                DropdownMenuItem(
                    text = { Text(stars(it)) },
                    leadingIcon = { Checkbox(it in filter.difficulties, onCheckedChange = null) },
                    onClick = { onChange(filter.copy(difficulties = filter.difficulties.toggle(it))) })
            }
        }
        MenuChip(
            stringResource(filter.progress?.let(::progressLabel) ?: R.string.sudokupad_any_progress),
            filter.progress != null
        ) { close ->
            (listOf(null) + Progress.entries).forEach {
                DropdownMenuItem(
                    text = { Text(stringResource(it?.let(::progressLabel) ?: R.string.sudokupad_any_progress)) },
                    onClick = { onChange(filter.copy(progress = it)); close() })
            }
        }
        FilterChip(
            filter.checkable, onClick = { onChange(filter.copy(checkable = !filter.checkable)) },
            label = { Text(stringResource(R.string.sudokupad_checkable)) })
        FilterChip(
            filter.video, onClick = { onChange(filter.copy(video = !filter.video)) },
            label = { Text(stringResource(R.string.sudokupad_has_video)) })
    }
    if (choosingRules) RulesDialog(filter, puzzles, onChange) { choosingRules = false }
}

/** Choose rules that a puzzle must have. */
@Composable
private fun RulesDialog(
    filter: SudokuPadFilter,
    puzzles: List<SudokuPadPuzzle>,
    onChange: (SudokuPadFilter) -> Unit,
    onDismiss: () -> Unit
) {
    val counts = remember(puzzles) {
        puzzles.flatMap { it.rules }.groupingBy { it }.eachCount().toList()
    }
    var byName by remember { mutableIntStateOf(0) }
    val sorted = remember(counts, byName) {
        if (byName == 1) counts.sortedBy { it.first.lowercase() }
        else counts.sortedWith(compareBy({ -it.second }, { it.first.lowercase() }))
    }
    AlertDialog(
        onDismissRequest = onDismiss,
        title = { Text(stringResource(R.string.sudokupad_rules_title)) },
        text = {
            Column {
                Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    FilterChip(byName == 0, onClick = { byName = 0 },
                        label = { Text(stringResource(R.string.sudokupad_most_common)) })
                    FilterChip(byName == 1, onClick = { byName = 1 },
                        label = { Text(stringResource(R.string.sudokupad_by_name)) })
                }
                LazyColumn(Modifier.heightIn(max = 480.dp)) {
                    items(sorted, key = { it.first }) { (rule, count) ->
                        DropdownMenuItem(
                            text = { Text(rule) },
                            leadingIcon = { Checkbox(rule in filter.rules, onCheckedChange = null) },
                            trailingIcon = { Text(count.toString()) },
                            onClick = { onChange(filter.copy(rules = filter.rules.toggle(rule))) })
                    }
                }
            }
        },
        confirmButton = {
            TextButton(onClick = onDismiss) { Text(stringResource(android.R.string.ok)) }
        },
        dismissButton = {
            TextButton(onClick = { onChange(filter.copy(rules = setOf())) }) {
                Text(stringResource(R.string.sudokupad_clear))
            }
        }
    )
}

@OptIn(ExperimentalFoundationApi::class)
@Composable
private fun PuzzleRow(
    puzzle: SudokuPadPuzzle, progress: Progress, onOpen: () -> Unit, onDetails: () -> Unit
) {
    Row(
        Modifier.fillMaxWidth()
            .combinedClickable(onClick = onOpen, onLongClick = onDetails)
            .padding(start = 16.dp, top = 8.dp, bottom = 8.dp),
        verticalAlignment = Alignment.CenterVertically
    ) {
        Column(Modifier.weight(1f)) {
            Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                Text(puzzle.title, Modifier.weight(1f, fill = false),
                    style = MaterialTheme.typography.titleMedium, fontWeight = FontWeight.SemiBold)
                if (progress != Progress.NEW) Text(
                    stringResource(progressLabel(progress)),
                    color = MaterialTheme.colorScheme.primary,
                    style = MaterialTheme.typography.labelLarge
                )
            }
            Summary(puzzle)
        }
        IconButton(onClick = onDetails) {
            Icon(painterResource(R.drawable.ic_more), stringResource(R.string.sudokupad_more))
        }
    }
}

@Composable
private fun Summary(puzzle: SudokuPadPuzzle) {
    val by = listOf(puzzle.author, puzzle.date).filter { it.isNotEmpty() }.joinToString(" \u00B7 ")
    val estimate = stringResource(R.string.sudokupad_estimate)
    val solves = pluralStringResource(
        R.plurals.sudokupad_solves, puzzle.timesSolved, puzzle.timesSolved)
    val numbers = listOfNotNull(
        puzzle.difficulty?.let { stars(it) + if (puzzle.difficultyIsEstimate) " $estimate" else "" },
        puzzle.rating?.let { "$it%" },
        solves.takeIf { puzzle.timesSolved > 0 },
        videoLength(puzzle).takeIf { it.isNotEmpty() }?.let { "\u25B6 $it" }
    ).joinToString("  ")
    val small = MaterialTheme.typography.bodySmall
    if (by.isNotEmpty()) Text(by, style = small)
    if (numbers.isNotEmpty()) Text(numbers, style = small)
    if (puzzle.rules.isNotEmpty())
        Text(puzzle.rules.joinToString(", "), style = small,
            color = MaterialTheme.colorScheme.onSurfaceVariant)
}

private fun stars(n: Int) = "\u2605".repeat(n) + "\u2606".repeat(5 - n)

private fun videoLength(puzzle: SudokuPadPuzzle) = puzzle.videoSeconds?.let {
    if (it >= 3600) "%d:%02d:%02d".format(it / 3600, it / 60 % 60, it % 60)
    else "%d:%02d".format(it / 60, it % 60)
} ?: ""

private fun progressLabel(p: Progress) = when (p) {
    Progress.NEW -> R.string.sudokupad_new
    Progress.STARTED -> R.string.sudokupad_started
    Progress.SOLVED -> R.string.sudokupad_solved
}

private fun <T> Set<T>.toggle(item: T): Set<T> = if (item in this) this - item else this + item

/** Which puzzles to show, and in what order. */
data class SudokuPadFilter(
    val text: String = "",
    val rules: Set<String> = setOf(),
    val difficulties: Set<Int> = setOf(),
    val progress: Progress? = null,
    val checkable: Boolean = false,
    val video: Boolean = false,
    val sort: Sort = Sort.POPULAR
) {
    enum class Sort(val label: Int, val order: Comparator<SudokuPadPuzzle>) {
        POPULAR(R.string.sudokupad_sort_popular, compareByDescending { it.timesSolved }),
        RATING(R.string.sudokupad_sort_rating,
            compareByDescending<SudokuPadPuzzle> { it.rating ?: -1 }.thenByDescending { it.timesSolved }),
        NEWEST(R.string.sudokupad_sort_newest, compareByDescending { it.date }),
        EASIEST(R.string.sudokupad_sort_easiest,
            compareBy<SudokuPadPuzzle> { it.difficulty ?: 9 }.thenByDescending { it.timesSolved }),
        HARDEST(R.string.sudokupad_sort_hardest,
            compareByDescending<SudokuPadPuzzle> { it.difficulty ?: 0 }.thenByDescending { it.timesSolved }),
        TITLE(R.string.sudokupad_sort_title, compareBy { it.title.lowercase() })
    }

    fun apply(puzzles: List<SudokuPadPuzzle>, progressOf: (String) -> Progress): List<SudokuPadPuzzle> {
        val words = if (text.contains("://")) listOf()
            else text.lowercase().split(Regex("\\s+")).filter { it.isNotEmpty() }
        return puzzles.filter { p ->
            val description = if (words.isEmpty()) "" else
                "${p.title} ${p.author} ${p.videoSolver} ${p.rules.joinToString(" ")}".lowercase()
            words.all { it in description }
                    && p.rules.containsAll(rules)
                    && (difficulties.isEmpty() || p.difficulty in difficulties)
                    && (progress == null || progressOf(p.id) == progress)
                    && (!checkable || p.rulesKnown == SudokuPadPuzzle.RulesKnown.ALL)
                    && (!video || p.videoUrl.isNotEmpty())
        }.sortedWith(compareByDescending<SudokuPadPuzzle> { it.isFromLink }.then(sort.order))
    }

    fun save(context: Context) = prefs(context).edit {
        putString("filterText", text)
        putStringSet("filterRules", rules)
        putStringSet("filterDifficulties", difficulties.map { it.toString() }.toSet())
        putString("filterProgress", progress?.name)
        putBoolean("filterCheckable", checkable)
        putBoolean("filterVideo", video)
        putString("filterSort", sort.name)
    }

    companion object {
        private fun prefs(context: Context) =
            context.getSharedPreferences("sudokupadFilter", Context.MODE_PRIVATE)

        fun load(context: Context): SudokuPadFilter = with(prefs(context)) {
            SudokuPadFilter(
                text = getString("filterText", null) ?: "",
                rules = getStringSet("filterRules", null)?.toSet() ?: setOf(),
                difficulties = getStringSet("filterDifficulties", null)
                    ?.mapNotNull { it.toIntOrNull() }?.toSet() ?: setOf(),
                progress = Progress.entries.find { it.name == getString("filterProgress", null) },
                checkable = getBoolean("filterCheckable", false),
                video = getBoolean("filterVideo", false),
                sort = Sort.entries.find { it.name == getString("filterSort", null) } ?: Sort.POPULAR
            )
        }
    }
}
