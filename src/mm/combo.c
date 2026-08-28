#include "combo.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

static int err(struct mm_parse_ctx *ctx, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(ctx->err, sizeof ctx->err, fmt, ap);
	va_end(ap);
	return -1;
}

/* ---------------------------------------------------------------- tokens */

/*
 * Splits on whitespace (or '|' when split_bars) at brace depth 0, so
 * "{+a +b}-0-200" and "_{none | mod}" stay single tokens.
 */
struct mm_tokens {
	char **v;
	size_t n;
};

static void tokens_free(struct mm_tokens *t)
{
	for (size_t i = 0; i < t->n; i++)
		free(t->v[i]);
	free(t->v);
	t->v = NULL;
	t->n = 0;
}

static void tokens_push(struct mm_tokens *t, const char *s, size_t len)
{
	while (len && isspace((unsigned char)s[0])) {
		s++;
		len--;
	}
	while (len && isspace((unsigned char)s[len - 1]))
		len--;
	if (!len)
		return;

	t->v = realloc(t->v, (t->n + 1) * sizeof(char *));
	t->v[t->n] = malloc(len + 1);
	memcpy(t->v[t->n], s, len);
	t->v[t->n][len] = 0;
	t->n++;
}

static void tokenize(const char *s, int split_bars, struct mm_tokens *out)
{
	int depth = 0;
	const char *start = s;

	memset(out, 0, sizeof *out);

	for (const char *p = s;; p++) {
		if (*p == '{')
			depth++;
		else if (*p == '}')
			depth--;

		int split = depth == 0 &&
			    (*p == 0 || (split_bars ? *p == '|'
					           : isspace((unsigned char)*p)));
		if (split) {
			tokens_push(out, start, p - start);
			start = p + 1;
		}
		if (!*p)
			break;
	}
}

/* ------------------------------------------------------------- durations */

/*
 * Strips a trailing "-min[-max]" duration off token (in place) and fills
 * d. Key names never contain '-', so trailing digit groups are durations.
 */
static void strip_duration(char *token, struct mm_duration *d)
{
	long nums[2];
	int n_nums = 0;
	char *end = token + strlen(token);

	d->min_ms = -1;
	d->max_ms = -1;

	while (n_nums < 2) {
		char *p = end;

		while (p > token && isdigit((unsigned char)p[-1]))
			p--;
		if (p == end || p == token || p[-1] != '-')
			break;
		/* Don't consume the release prefix of a bare "-5". */
		if (p - 1 == token)
			break;

		nums[n_nums++] = atol(p);
		end = p - 1;
	}

	if (n_nums == 1) {
		d->min_ms = nums[0];
	} else if (n_nums == 2) {
		d->min_ms = nums[1];
		d->max_ms = nums[0];
	}
	*end = 0;
}

static int strip_suffix(char *token, char c)
{
	size_t len = strlen(token);
	if (len && token[len - 1] == c) {
		token[len - 1] = 0;
		return 1;
	}
	return 0;
}

/* ------------------------------------------------------------ key lookup */

static int parse_keyref(struct mm_parse_ctx *ctx, const char *name,
			int negated, struct mm_keyref *out)
{
	struct mm_alias *alias = mm_alias_lookup(ctx->aliases, name);

	memset(out, 0, sizeof *out);
	out->negated = negated;
	out->alias = -1;
	out->key = -1;

	if (alias) {
		out->keys = alias->keys;
		out->alias = (int)(alias - ctx->aliases->v);
		return 0;
	}

	int key = mm_key_lookup(ctx->reg, name);
	if (key < 0)
		return err(ctx, "unknown key or alias: %s", name);

	mm_keyset_add(&out->keys, key);
	out->key = key;
	return 0;
}

/* Fills a keyset from a space-separated key/alias list. */
static int parse_keyset(struct mm_parse_ctx *ctx, const char *list,
			struct mm_keyset *out)
{
	struct mm_tokens toks;

	mm_keyset_clear(out);
	tokenize(list, 0, &toks);

	for (size_t i = 0; i < toks.n; i++) {
		struct mm_alias *alias = mm_alias_lookup(ctx->aliases, toks.v[i]);
		if (alias) {
			mm_keyset_union(out, &alias->keys);
			continue;
		}
		int key = mm_key_lookup(ctx->reg, toks.v[i]);
		if (key < 0) {
			err(ctx, "unknown key or alias: %s", toks.v[i]);
			tokens_free(&toks);
			return -1;
		}
		mm_keyset_add(out, key);
	}

	tokens_free(&toks);
	return 0;
}

/* ----------------------------------------------------------------- moves */

static int is_wait_token(const char *t)
{
	if (!strncmp(t, "wait", 4) || !strncmp(t, "+wait", 5))
		return 1;
	return (t[0] == '#' || t[0] == '+') &&
	       (t[1] == '{' || (t[1] == '!' && t[2] == '{'));
}

static int parse_wait(struct mm_parse_ctx *ctx, const char *token,
		      struct mm_move *m)
{
	char buf[512];
	char *t = buf;

	if (strlen(token) >= sizeof buf)
		return err(ctx, "token too long: %s", token);
	strcpy(buf, token);

	memset(m, 0, sizeof *m);
	m->kind = MM_MOVE_WAIT;
	m->scope = MM_WAIT_KEYS;
	strip_duration(t, &m->duration);

	if (!strcmp(t, "wait") || !strcmp(t, "+wait")) {
		m->wait_eat = t[0] == '+';
		return 0; /* empty ignore set: a plain time gap */
	}

	m->wait_eat = *t == '+';
	t++;
	if (*t == '!') {
		m->all_except = 1;
		t++;
	}

	size_t len = strlen(t);
	if (*t != '{' || t[len - 1] != '}')
		return err(ctx, "malformed wait: %s", token);
	t[len - 1] = 0;
	t++;

	if (!strcmp(t, "*")) {
		m->all_except = 1; /* AllExcept(empty) = every key */
		mm_keyset_clear(&m->ignored);
		return 0;
	}
	if (!strcmp(t, "+")) {
		m->scope = MM_WAIT_PRESSES;
		return 0;
	}
	if (!strcmp(t, "-")) {
		m->scope = MM_WAIT_RELEASES;
		return 0;
	}

	return parse_keyset(ctx, t, &m->ignored);
}

/*
 * Parses one key-move token into one or more moves ("*alias" expands to
 * one move per member). Returns the number of moves written to out[], or
 * -1 on error. out must hold MM_MAX_KEYS entries; *at_least_one is set
 * when the token carried the '+' suffix.
 */
static int parse_key_move(struct mm_parse_ctx *ctx, const char *token,
			  struct mm_move *out, int *at_least_one)
{
	char buf[256];
	char *t = buf;
	struct mm_move m;

	if (strlen(token) >= sizeof buf)
		return err(ctx, "token too long: %s", token);
	strcpy(buf, token);

	memset(&m, 0, sizeof m);

	switch (*t) {
	case '+':
		m.kind = MM_MOVE_PRESS;
		m.eat = 1;
		t++;
		break;
	case '#':
		m.kind = MM_MOVE_PRESS;
		m.eat = 0;
		t++;
		break;
	case '-':
		m.kind = MM_MOVE_RELEASE;
		t++;
		break;
	default:
		m.kind = MM_MOVE_TAP;
		m.eat = 1;
		break;
	}

	int negated = 0, expand = 0;
	if (*t == '!') {
		negated = 1;
		t++;
	}
	if (*t == '*') {
		expand = 1;
		t++;
	}

	/* The ?/+ suffix sits after the duration in the token. */
	int optional = 0;
	*at_least_one = 0;
	if (strip_suffix(t, '?'))
		optional = 1;
	else if (strip_suffix(t, '+'))
		*at_least_one = 1;

	strip_duration(t, &m.duration);
	m.optional = optional || *at_least_one;

	if (negated && expand)
		return err(ctx, "cannot combine ! and *: %s", token);

	if (!expand) {
		if (parse_keyref(ctx, t, negated, &m.key) < 0)
			return -1;
		out[0] = m;
		return 1;
	}

	struct mm_alias *alias = mm_alias_lookup(ctx->aliases, t);
	if (!alias)
		return err(ctx, "unknown alias: %s", t);

	for (size_t i = 0; i < alias->n_members; i++) {
		out[i] = m;
		out[i].expanded = 1;
		memset(&out[i].key, 0, sizeof out[i].key);
		out[i].key.alias = (int)(alias - ctx->aliases->v);
		out[i].key.key = alias->members[i];
		out[i].key.negated = 0;
		mm_keyset_add(&out[i].key.keys, alias->members[i]);
	}

	return (int)alias->n_members;
}

/* --------------------------------------------------------------- movesets */

static struct mm_moveset *push_set(struct mm_combo *c)
{
	c->sets = realloc(c->sets, (c->n_sets + 1) * sizeof(*c->sets));
	memset(&c->sets[c->n_sets], 0, sizeof(*c->sets));
	return &c->sets[c->n_sets++];
}

static void set_push_move(struct mm_moveset *set, const struct mm_move *m)
{
	set->moves = realloc(set->moves, (set->n + 1) * sizeof(*set->moves));
	set->moves[set->n++] = *m;
}

static int parse_brace_set(struct mm_parse_ctx *ctx, const char *token,
			   struct mm_combo *c)
{
	char buf[1024];
	struct mm_duration set_dur;
	struct mm_tokens toks;
	struct mm_moveset *set;
	int rc = -1;

	if (strlen(token) >= sizeof buf)
		return err(ctx, "token too long: %s", token);
	strcpy(buf, token);

	strip_duration(buf, &set_dur);

	size_t len = strlen(buf);
	if (buf[0] != '{' || buf[len - 1] != '}')
		return err(ctx, "malformed move set: %s", token);
	buf[len - 1] = 0;

	set = push_set(c);
	set->any_order = 1;

	tokenize(buf + 1, 0, &toks);

	struct mm_duration wait_dur = {-1, -1};
	int have_wait_dur = 0;

	for (size_t i = 0; i < toks.n; i++) {
		struct mm_move moves[MM_MAX_KEYS];
		int n;

		if (is_wait_token(toks.v[i])) {
			struct mm_move w;
			if (parse_wait(ctx, toks.v[i], &w) < 0)
				goto out;
			if (w.duration.min_ms >= 0 || w.duration.max_ms >= 0) {
				wait_dur = w.duration;
				have_wait_dur = 1;
			}
			set_push_move(set, &w);
			continue;
		}

		int alo = 0;
		n = parse_key_move(ctx, toks.v[i], moves, &alo);
		if (n < 0)
			goto out;
		if (alo)
			set->at_least_one = 1;
		for (int j = 0; j < n; j++)
			set_push_move(set, &moves[j]);
	}

	/*
	 * A wait's explicit duration inside braces becomes the duration of
	 * every key move in the set; a suffix duration on the braces does
	 * the same.
	 */
	if (set_dur.min_ms >= 0 || set_dur.max_ms >= 0) {
		wait_dur = set_dur;
		have_wait_dur = 1;
	}
	if (have_wait_dur)
		for (size_t i = 0; i < set->n; i++)
			if (set->moves[i].kind != MM_MOVE_WAIT)
				set->moves[i].duration = wait_dur;

	rc = 0;
out:
	tokens_free(&toks);
	return rc;
}

/* ---------------------------------------------------------- preconditions */

static int block_is_app(struct mm_parse_ctx *ctx, const char *content)
{
	struct mm_tokens toks;
	int is_app = 0;

	tokenize(content, 0, &toks);
	for (size_t i = 0; i < toks.n; i++) {
		char *t = toks.v[i];
		if (!strcmp(t, "|") || !strcmp(t, "none"))
			continue;
		/* '*'-joined alternatives are always key sets */
		if (strchr(t, '*'))
			continue;
		if (!mm_alias_lookup(ctx->aliases, t) &&
		    mm_key_lookup(ctx->reg, t) < 0)
			is_app = 1;
	}
	tokens_free(&toks);
	return is_app;
}

static void push_app(char ***v, size_t *n, const char *name)
{
	*v = realloc(*v, (*n + 1) * sizeof(char *));
	(*v)[*n] = strdup(name);
	(*n)++;
}

static int parse_pressed_group(struct mm_parse_ctx *ctx, const char *s,
			       struct mm_pressed_group *g)
{
	struct mm_tokens toks;

	memset(g, 0, sizeof *g);
	tokenize(s, 0, &toks);

	if (toks.n == 1 && !strcmp(toks.v[0], "none")) {
		g->none = 1;
		tokens_free(&toks);
		return 0;
	}

	for (size_t i = 0; i < toks.n; i++) {
		struct mm_keyset set;
		char *t = toks.v[i];

		/* x*y joins alternatives into one set */
		mm_keyset_clear(&set);
		for (char *part = strtok(t, "*"); part;
		     part = strtok(NULL, "*")) {
			struct mm_keyset one;
			if (parse_keyset(ctx, part, &one) < 0) {
				tokens_free(&toks);
				return -1;
			}
			mm_keyset_union(&set, &one);
		}

		g->sets = realloc(g->sets, (g->n + 1) * sizeof(*g->sets));
		g->sets[g->n++] = set;
	}

	tokens_free(&toks);
	return 0;
}

static int parse_precondition(struct mm_parse_ctx *ctx, char type,
			      const char *content, struct mm_precondition *pre)
{
	if (block_is_app(ctx, content)) {
		struct mm_tokens toks;
		tokenize(content, 1, &toks);
		for (size_t i = 0; i < toks.n; i++) {
			if (type == '_')
				push_app(&pre->apps_must, &pre->n_apps_must,
					 toks.v[i]);
			else
				push_app(&pre->apps_must_not,
					 &pre->n_apps_must_not, toks.v[i]);
		}
		tokens_free(&toks);
		return 0;
	}

	if (type == '^') {
		if (pre->has_unpressed)
			return err(ctx, "duplicate ^{} block");
		pre->has_unpressed = 1;
		return parse_keyset(ctx, content, &pre->unpressed);
	}

	if (pre->n_pressed)
		return err(ctx, "duplicate _{} block");

	struct mm_tokens groups;
	tokenize(content, 1, &groups);
	for (size_t i = 0; i < groups.n; i++) {
		struct mm_pressed_group g;
		if (parse_pressed_group(ctx, groups.v[i], &g) < 0) {
			tokens_free(&groups);
			return -1;
		}
		pre->pressed = realloc(pre->pressed,
				       (pre->n_pressed + 1) * sizeof(g));
		pre->pressed[pre->n_pressed++] = g;
	}
	tokens_free(&groups);
	return 0;
}

/* ----------------------------------------------------------------- combo */

static int parse_combo(struct mm_parse_ctx *ctx, const char *s,
		       struct mm_combo *c)
{
	struct mm_tokens toks;
	size_t i = 0;
	int rc = -1;

	memset(c, 0, sizeof *c);
	tokenize(s, 0, &toks);

	if (!toks.n) {
		tokens_free(&toks);
		return err(ctx, "empty combo");
	}

	/* Leading ^{...} / _{...} blocks are preconditions. */
	for (; i < toks.n; i++) {
		char *t = toks.v[i];
		size_t len = strlen(t);

		if ((t[0] != '^' && t[0] != '_') || t[1] != '{')
			break;
		if (t[len - 1] != '}') {
			err(ctx, "malformed precondition: %s", t);
			goto out;
		}
		t[len - 1] = 0;
		if (parse_precondition(ctx, t[0], t + 2, &c->pre) < 0)
			goto out;
	}

	for (; i < toks.n; i++) {
		char *t = toks.v[i];

		if (t[0] == '{') {
			if (parse_brace_set(ctx, t, c) < 0)
				goto out;
			continue;
		}

		if (is_wait_token(t)) {
			struct mm_move w;
			if (parse_wait(ctx, t, &w) < 0)
				goto out;
			struct mm_moveset *set = push_set(c);
			set->wait_only = 1;
			set_push_move(set, &w);
			continue;
		}

		struct mm_move moves[MM_MAX_KEYS];
		int at_least_one = 0;
		int n = parse_key_move(ctx, t, moves, &at_least_one);
		if (n < 0)
			goto out;
		/* Expanded aliases outside braces become sequential sets. */
		for (int j = 0; j < n; j++) {
			struct mm_moveset *set = push_set(c);
			set->at_least_one = at_least_one;
			set_push_move(set, &moves[j]);
		}
	}

	rc = 0;
out:
	tokens_free(&toks);
	return rc;
}

int mm_parse_combolist(struct mm_parse_ctx *ctx, const char *s,
		       struct mm_combolist *out)
{
	struct mm_tokens alts;

	memset(out, 0, sizeof *out);
	ctx->err[0] = 0;

	tokenize(s, 1, &alts);
	if (!alts.n) {
		tokens_free(&alts);
		return err(ctx, "empty combo property");
	}

	for (size_t i = 0; i < alts.n; i++) {
		struct mm_combo c;
		if (parse_combo(ctx, alts.v[i], &c) < 0) {
			tokens_free(&alts);
			mm_combolist_free(out);
			return -1;
		}
		out->v = realloc(out->v, (out->n + 1) * sizeof(c));
		out->v[out->n++] = c;
	}

	tokens_free(&alts);
	return 0;
}

/* ----------------------------------------------------------------- free */

static void combo_free(struct mm_combo *c)
{
	for (size_t i = 0; i < c->n_sets; i++)
		free(c->sets[i].moves);
	free(c->sets);
	for (size_t i = 0; i < c->pre.n_pressed; i++)
		free(c->pre.pressed[i].sets);
	free(c->pre.pressed);
	for (size_t i = 0; i < c->pre.n_apps_must; i++)
		free(c->pre.apps_must[i]);
	free(c->pre.apps_must);
	for (size_t i = 0; i < c->pre.n_apps_must_not; i++)
		free(c->pre.apps_must_not[i]);
	free(c->pre.apps_must_not);
}

void mm_combolist_free(struct mm_combolist *list)
{
	for (size_t i = 0; i < list->n; i++)
		combo_free(&list->v[i]);
	free(list->v);
	list->v = NULL;
	list->n = 0;
}

/* ----------------------------------------------------------------- dump */

static void cat(char *buf, size_t sz, const char *fmt, ...)
{
	size_t len = strlen(buf);
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf + len, sz - len, fmt, ap);
	va_end(ap);
}

static void dump_duration(const struct mm_duration *d, char *buf, size_t sz)
{
	if (d->min_ms < 0)
		return;
	if (d->max_ms < 0)
		cat(buf, sz, "-%ld", d->min_ms);
	else
		cat(buf, sz, "-%ld-%ld", d->min_ms, d->max_ms);
}

static void dump_keyset(const struct mm_parse_ctx *ctx,
			const struct mm_keyset *set, char *buf, size_t sz)
{
	int first = 1;
	for (size_t k = 0; k < ctx->reg->n; k++)
		if (mm_keyset_has(set, (int)k)) {
			cat(buf, sz, first ? "%s" : " %s",
			    mm_key_name(ctx->reg, (int)k));
			first = 0;
		}
}

static void dump_move(const struct mm_parse_ctx *ctx, const struct mm_move *m,
		      char *buf, size_t sz)
{
	if (m->kind == MM_MOVE_WAIT) {
		if (m->scope == MM_WAIT_PRESSES) {
			cat(buf, sz, "%s{+}", m->wait_eat ? "+" : "#");
		} else if (m->scope == MM_WAIT_RELEASES) {
			cat(buf, sz, "%s{-}", m->wait_eat ? "+" : "#");
		} else if (m->all_except && mm_keyset_empty(&m->ignored)) {
			cat(buf, sz, "%s{*}", m->wait_eat ? "+" : "#");
		} else if (mm_keyset_empty(&m->ignored)) {
			cat(buf, sz, "%swait", m->wait_eat ? "+" : "");
		} else {
			cat(buf, sz, "%s%s{", m->wait_eat ? "+" : "#",
			    m->all_except ? "!" : "");
			dump_keyset(ctx, &m->ignored, buf, sz);
			cat(buf, sz, "}");
		}
		dump_duration(&m->duration, buf, sz);
		return;
	}

	if (m->kind == MM_MOVE_PRESS)
		cat(buf, sz, m->eat ? "+" : "#");
	else if (m->kind == MM_MOVE_RELEASE)
		cat(buf, sz, "-");

	if (m->key.negated)
		cat(buf, sz, "!");

	if (m->key.key >= 0)
		cat(buf, sz, "%s", mm_key_name(ctx->reg, m->key.key));
	else if (m->key.alias >= 0)
		cat(buf, sz, "%s", ctx->aliases->v[m->key.alias].name);

	dump_duration(&m->duration, buf, sz);
	if (m->optional)
		cat(buf, sz, "?");
}

void mm_combo_dump(const struct mm_parse_ctx *ctx, const struct mm_combo *c,
		   char *buf, size_t sz)
{
	buf[0] = 0;

	if (c->pre.has_unpressed) {
		cat(buf, sz, "^{");
		dump_keyset(ctx, &c->pre.unpressed, buf, sz);
		cat(buf, sz, "} ");
	}
	for (size_t i = 0; i < c->pre.n_apps_must_not; i++)
		cat(buf, sz, "^{%s} ", c->pre.apps_must_not[i]);
	if (c->pre.n_pressed) {
		cat(buf, sz, "_{");
		for (size_t i = 0; i < c->pre.n_pressed; i++) {
			struct mm_pressed_group *g = &c->pre.pressed[i];
			if (i)
				cat(buf, sz, " | ");
			if (g->none) {
				cat(buf, sz, "none");
				continue;
			}
			for (size_t j = 0; j < g->n; j++) {
				if (j)
					cat(buf, sz, " ");
				cat(buf, sz, "[");
				dump_keyset(ctx, &g->sets[j], buf, sz);
				cat(buf, sz, "]");
			}
		}
		cat(buf, sz, "} ");
	}
	for (size_t i = 0; i < c->pre.n_apps_must; i++)
		cat(buf, sz, "_{app:%s} ", c->pre.apps_must[i]);

	for (size_t i = 0; i < c->n_sets; i++) {
		struct mm_moveset *set = &c->sets[i];

		if (i)
			cat(buf, sz, " ");

		if (set->any_order)
			cat(buf, sz, "{");
		for (size_t j = 0; j < set->n; j++) {
			if (j)
				cat(buf, sz, " ");
			dump_move(ctx, &set->moves[j], buf, sz);
		}
		if (set->any_order)
			cat(buf, sz, "}");
		if (set->at_least_one)
			cat(buf, sz, "+");
	}
}
