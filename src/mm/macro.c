/* Macro output parser: the part after "->" in a macro property. */

#include "command.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

static void macro_push(struct mm_macro *m, const struct mm_macro_move *mv)
{
	m->moves = realloc(m->moves, (m->n + 1) * sizeof(*m->moves));
	m->moves[m->n++] = *mv;
}

static int parse_output_keyref(struct mm_parse_ctx *ctx, const char *name,
			       struct mm_keyref *out)
{
	struct mm_alias *alias = mm_alias_lookup(ctx->aliases, name);

	memset(out, 0, sizeof *out);
	out->alias = -1;
	out->key = -1;

	if (alias) {
		out->keys = alias->keys;
		out->alias = (int)(alias - ctx->aliases->v);
		return 0;
	}
	int key = mm_key_lookup(ctx->reg, name);
	if (key < 0) {
		snprintf(ctx->err, sizeof ctx->err,
			 "unknown key or alias in macro output: %s", name);
		return -1;
	}
	mm_keyset_add(&out->keys, key);
	out->key = key;
	return 0;
}

/*
 * Remap forms: "alias=z" (broadcast), "alias=k1 k2 ..." (positional),
 * "alias.a=x alias.b=y" (per-key). Several space-separated entries.
 */
static int parse_remap(struct mm_parse_ctx *ctx, const char *s,
		       struct mm_macro *m)
{
	char buf[512];
	char *save = NULL;

	if (strlen(s) >= sizeof buf) {
		snprintf(ctx->err, sizeof ctx->err, "remap too long");
		return -1;
	}
	strcpy(buf, s);

	/* Positional form: one '=' total, several target keys. */
	char *eq = strchr(buf, '=');
	if (eq && !strchr(eq + 1, '=') && strchr(eq + 1, ' ')) {
		*eq = 0;
		struct mm_alias *alias = mm_alias_lookup(ctx->aliases, buf);
		if (!alias) {
			snprintf(ctx->err, sizeof ctx->err,
				 "unknown remap alias: %s", buf);
			return -1;
		}
		size_t i = 0;
		for (char *tok = strtok_r(eq + 1, " \t", &save); tok;
		     tok = strtok_r(NULL, " \t", &save), i++) {
			int to = mm_key_lookup(ctx->reg, tok);
			if (to < 0 || i >= alias->n_members) {
				snprintf(ctx->err, sizeof ctx->err,
					 "bad remap target: %s", tok);
				return -1;
			}
			m->remaps = realloc(
			    m->remaps, (m->n_remaps + 1) * sizeof(*m->remaps));
			m->remaps[m->n_remaps].alias =
			    (int)(alias - ctx->aliases->v);
			m->remaps[m->n_remaps].from_key = alias->members[i];
			m->remaps[m->n_remaps].to_key = to;
			m->n_remaps++;
		}
		m->positional = 1;
		return 0;
	}

	for (char *tok = strtok_r(buf, " \t", &save); tok;
	     tok = strtok_r(NULL, " \t", &save)) {
		char *teq = strchr(tok, '=');
		if (!teq) {
			snprintf(ctx->err, sizeof ctx->err, "bad remap: %s",
				 tok);
			return -1;
		}
		*teq = 0;
		char *dot = strchr(tok, '.');
		const char *alias_name = tok;
		const char *from_name = NULL;
		if (dot) {
			*dot = 0;
			from_name = dot + 1;
		}
		struct mm_alias *alias = mm_alias_lookup(ctx->aliases, alias_name);
		int to = mm_key_lookup(ctx->reg, teq + 1);
		if (!alias || to < 0) {
			snprintf(ctx->err, sizeof ctx->err, "bad remap: %s=%s",
				 alias_name, teq + 1);
			return -1;
		}
		int from = -1;
		if (from_name) {
			from = mm_key_lookup(ctx->reg, from_name);
			if (from < 0) {
				snprintf(ctx->err, sizeof ctx->err,
					 "bad remap source: %s", from_name);
				return -1;
			}
		}
		m->remaps = realloc(m->remaps,
				    (m->n_remaps + 1) * sizeof(*m->remaps));
		m->remaps[m->n_remaps].alias = (int)(alias - ctx->aliases->v);
		m->remaps[m->n_remaps].from_key = from;
		m->remaps[m->n_remaps].to_key = to;
		m->n_remaps++;
	}
	return 0;
}

int mm_parse_macro(struct mm_parse_ctx *ctx, const char *s,
		   struct mm_macro *out)
{
	memset(out, 0, sizeof *out);

	/* Optional remap: "remap -> output". */
	const char *arrow = strstr(s, "->");
	if (arrow) {
		char remap[512];
		size_t len = arrow - s;
		if (len >= sizeof remap) {
			snprintf(ctx->err, sizeof ctx->err, "remap too long");
			return -1;
		}
		memcpy(remap, s, len);
		remap[len] = 0;
		/* Trim */
		char *r = remap;
		while (isspace((unsigned char)*r))
			r++;
		char *e = r + strlen(r);
		while (e > r && isspace((unsigned char)e[-1]))
			*--e = 0;
		if (parse_remap(ctx, r, out) < 0)
			return -1;
		s = arrow + 2;
	}

	const char *p = s;
	while (*p) {
		while (isspace((unsigned char)*p))
			p++;
		if (!*p)
			break;

		struct mm_macro_move mv;
		memset(&mv, 0, sizeof mv);
		mv.key.alias = -1;
		mv.key.key = -1;

		if (*p == '\'') {
			const char *end = strchr(p + 1, '\'');
			if (!end) {
				snprintf(ctx->err, sizeof ctx->err,
					 "unterminated string in macro");
				goto fail;
			}
			mv.kind = MM_MACRO_TEXT;
			mv.text = malloc(end - p);
			memcpy(mv.text, p + 1, end - p - 1);
			mv.text[end - p - 1] = 0;
			macro_push(out, &mv);
			p = end + 1;
			continue;
		}

		char token[128];
		size_t tl = 0;
		while (*p && !isspace((unsigned char)*p) &&
		       tl < sizeof token - 1)
			token[tl++] = *p++;
		token[tl] = 0;

		if (!strncmp(token, "wait-", 5)) {
			mv.kind = MM_MACRO_WAIT;
			mv.wait_ms = atol(token + 5);
			macro_push(out, &mv);
			continue;
		}

		const char *name = token;
		switch (token[0]) {
		case '+':
			mv.kind = MM_MACRO_OS_PRESS;
			name++;
			break;
		case '-':
			mv.kind = MM_MACRO_OS_RELEASE;
			name++;
			break;
		case '#':
			mv.kind = MM_MACRO_WATCH_PRESS;
			name++;
			break;
		case '~':
			mv.kind = MM_MACRO_WATCH_RELEASE;
			name++;
			break;
		default:
			mv.kind = MM_MACRO_WATCH_TAP;
			break;
		}
		if (parse_output_keyref(ctx, name, &mv.key) < 0)
			goto fail;
		macro_push(out, &mv);
	}
	return 0;

fail:
	mm_macro_free(out);
	return -1;
}

void mm_macro_free(struct mm_macro *m)
{
	for (size_t i = 0; i < m->n; i++)
		free(m->moves[i].text);
	free(m->moves);
	free(m->remaps);
	memset(m, 0, sizeof *m);
}

void mm_command_free(struct mm_command *c)
{
	free(c->name);
	mm_macro_free(&c->macro);
	memset(c, 0, sizeof *c);
}
