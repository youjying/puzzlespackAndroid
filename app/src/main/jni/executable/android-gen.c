#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "../puzzles.h"
#include "../android.h"

#define USAGE "Usage: puzzles-gen gamename [params | - | --seed seed | --desc desc]\n"

/* Params that are too long for a command line come on standard input. */
static char *read_stdin(void) {
	size_t len = 0, size = 65536;
	char *buf = snewn(size + 1, char);
	ssize_t got;
	while ((got = read(0, buf + len, size - len)) > 0) {
		len += got;
		if (len == size) {
			size *= 2;
			buf = sresize(buf, size + 1, char);
		}
	}
	buf[len] = '\0';
	return buf;
}

void serialise_write(__attribute__((unused)) void *ctx, const void *buf, int len) {
	write(1, buf, (size_t) len);
}


int main(int argc, const char *argv[]) {
	if (argc < 2 || argc > 4) {
		fprintf(stderr, USAGE);
		exit(1);
	}
	int defmode = DEF_PARAMS;
	if (argc >= 4) {
		if (!strcmp(argv[2], "--seed")) {
			defmode = DEF_SEED;
		} else if (!strcmp(argv[2], "--desc")) {
			defmode = DEF_DESC;
		} else {
			fprintf(stderr, USAGE);
			exit(1);
		}
	}

	const game *thegame = game_by_name(argv[1]);

	if (!thegame) {
		fprintf(stderr, "Game name not recognised\n");
		exit(1);
	}

	frontend *fe = snew(frontend);
	memset(fe, 0, sizeof(frontend));
	fe->me = midend_new(fe, thegame, &null_drawing, fe);

	const char* error = NULL;
	game_params *params = NULL;
	if (argc == 3 && !strcmp(argv[2], "-")) {
		char *tmp = read_stdin();
		params = params_from_str(thegame, tmp, &error);
		sfree(tmp);
	} else if (defmode == DEF_PARAMS) {
		params = params_from_str(thegame, (argc >= 3 && strlen(argv[2]) > 0) ? argv[2] : NULL, &error);
	} else {
		char *tmp = dupstr(argv[3]);
		error = midend_game_id_int(fe->me, tmp, defmode, false);
		sfree(tmp);
	}
	if (error) {
		fprintf(stderr, "%s\n", error);
		exit(1);
	}
	if (defmode == DEF_PARAMS) midend_set_params(fe->me, params);
	midend_new_game(fe->me);

	// We need a save not just a desc: aux info contains solution
	midend_serialise(fe->me, serialise_write, NULL);
	exit(0);
}
