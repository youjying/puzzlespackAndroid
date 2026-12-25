/*
 * contrib-android.h: adapt the back ends in this directory to the
 * Android port's version of struct game.
 *
 * Include this just before the definition of 'thegame'. On every other
 * platform it does nothing. Chris Boyle's Android port differs in two
 * hooks that these puzzles implement:
 *
 *  - changed_state() returns whether the player has just completed the
 *    puzzle, which makes the app show its completion dialog;
 *  - request_keys() also says which on-screen arrow keys to offer, and
 *    fills in an extra field of each key.
 *
 * The including file must define game_changed_state() and
 * game_flash_length() by those names and, if it defines
 * game_request_keys(), must #define CONTRIB_REQUEST_KEYS first. If the
 * puzzle also accepts 'M' to fill in every pencil mark, it should
 * #define CONTRIB_M_KEY as well: the app offers that as an extra key,
 * as it does in Solo and its relatives.
 */

#ifdef ANDROID

static bool contrib_changed_state(game_ui *ui, const game_state *oldstate,
                                  const game_state *newstate)
{
    if (ui)
        game_changed_state(ui, oldstate, newstate);
    /* All of these puzzles flash exactly when the player solves them. */
    return oldstate && game_flash_length(oldstate, newstate, +1, ui) > 0;
}
#define game_changed_state contrib_changed_state

#ifdef CONTRIB_REQUEST_KEYS
static key_label *contrib_request_keys(const game_params *params, int *nkeys,
                                       int *arrow_mode)
{
    key_label *keys = game_request_keys(params, nkeys);
    int i;

#ifdef CONTRIB_M_KEY
    keys = sresize(keys, *nkeys + 1, key_label);
    keys[*nkeys].button = 'M';
    keys[*nkeys].label = dupstr("Mark");
    ++*nkeys;
#endif

    for (i = 0; i < *nkeys; i++)
        keys[i].needs_arrows = false;
    *arrow_mode = ANDROID_ARROWS_LEFT_RIGHT;
    return keys;
}
#define game_request_keys contrib_request_keys
#endif

#endif /* ANDROID */
