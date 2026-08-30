#include "config.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#define MM_RESERVED_MODE "previous-mode-from-history-stack"
#define MM_IDLE_MODE "idle-mode"

static int fail(char *err, size_t errsz, const char *fmt, ...)
{
	va_list ap;

	if (!err || !errsz)
		return -1;
	va_start(ap, fmt);
	vsnprintf(err, errsz, fmt, ap);
	va_end(ap);
	return -1;
}

static char *xstrdup(const char *s)
{
	char *d = malloc(strlen(s) + 1);
	strcpy(d, s);
	return d;
}

/* Strips leading/trailing whitespace from [s, s+len) into a fresh string. */
static char *trim_dup(const char *s, size_t len)
{
	char *d;

	while (len && isspace((unsigned char)s[0])) {
		s++;
		len--;
	}
	while (len && isspace((unsigned char)s[len - 1]))
		len--;
	d = malloc(len + 1);
	memcpy(d, s, len);
	d[len] = 0;
	return d;
}

static int str_ends_with(const char *s, const char *suffix)
{
	size_t sl = strlen(s), xl = strlen(suffix);
	return sl >= xl && !strcmp(s + sl - xl, suffix);
}

/* ------------------------------------------------------- properties lines */

/*
 * Mirrors mousemaster's PropertiesReader: strips each line, skips blanks
 * and (outside a continuation) # / ! comments, joins lines ending in an
 * unescaped backslash, and unescapes doubled backslashes.
 */
static void logical_lines(const char *const *raw, size_t nraw, char ***out,
			  size_t *nout)
{
	char *acc = NULL;
	size_t acclen = 0;

	*out = NULL;
	*nout = 0;

	for (size_t i = 0; i < nraw; i++) {
		char *line = trim_dup(raw[i], strlen(raw[i]));
		size_t len = strlen(line);
		size_t backslashes = 0;

		if (!len || (!acclen && (line[0] == '#' || line[0] == '!'))) {
			free(line);
			continue;
		}

		while (backslashes < len &&
		       line[len - 1 - backslashes] == '\\')
			backslashes++;

		if (backslashes % 2 == 1) {
			acc = realloc(acc, acclen + len);
			memcpy(acc + acclen, line, len - 1);
			acclen += len - 1;
			free(line);
			continue;
		}

		acc = realloc(acc, acclen + len + 1);
		memcpy(acc + acclen, line, len + 1);
		free(line);

		/* Unescape doubled backslashes in place. */
		char *r = acc, *w = acc;
		while (*r) {
			if (r[0] == '\\' && r[1] == '\\')
				r++;
			*w++ = *r++;
		}
		*w = 0;

		*out = realloc(*out, (*nout + 1) * sizeof(char *));
		(*out)[(*nout)++] = acc;
		acc = NULL;
		acclen = 0;
	}
	free(acc);
}

struct pline {
	char *key;
	char *val;
};

static void plines_free(struct pline *v, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		free(v[i].key);
		free(v[i].val);
	}
	free(v);
}

static int split_plines(char **lines, size_t n, struct pline **out,
			size_t *nout, char *err, size_t errsz)
{
	struct pline *v = calloc(n ? n : 1, sizeof(*v));

	*out = v;
	*nout = 0;
	for (size_t i = 0; i < n; i++) {
		const char *eq = strchr(lines[i], '=');

		if (!eq)
			return fail(err, errsz,
				    "Invalid property %s: expected <property key>=<property value>",
				    lines[i]);
		v[i].key = trim_dup(lines[i], eq - lines[i]);
		v[i].val = trim_dup(eq + 1, strlen(eq + 1));
		(*nout)++;
		if (!v[i].key[0])
			return fail(err, errsz,
				    "Invalid property %s: property key cannot be blank",
				    lines[i]);
		if (!v[i].val[0])
			return fail(err, errsz,
				    "Invalid property %s: property value cannot be blank",
				    lines[i]);
		for (size_t j = 0; j < i; j++)
			if (!strcmp(v[j].key, v[i].key))
				return fail(err, errsz,
					    "Property %s is defined twice",
					    v[i].key);
	}
	return 0;
}

/* ------------------------------------------------------------ key preload */

static const char *const named_keys[] = {
    "tab", "enter", "leftshift", "leftctrl", "leftalt", "rightshift",
    "rightctrl", "rightalt", "pause", "scrolllock", "capslock", "esc",
    "space", "pageup", "pagedown", "end", "home", "leftarrow", "uparrow",
    "rightarrow", "downarrow", "printscreen", "insert", "del", "break",
    "backspace", "leftwin", "rightwin", "menu", "numpadmultiply",
    "numpadadd", "numpadsubtract", "numpaddecimal", "numpaddivide",
    "numlock", "leftcurlybrace", "rightcurlybrace", "caret", "pipe",
    "underscore", "plus", "minus", "hash", "backslash",
};

/* Combo preconditions can read these; mousemaster presses them itself. */
static const char *const builtin_virtual_keys[] = {
    "isidling", "ismoving", "iswheeling", "ismousepressing",
    "isleftmousepressing", "ismiddlemousepressing", "isrightmousepressing",
    "isunhandledkeypressing", "ishintmeshempty", "iswindows", "ismacos",
};

static void preload_keys(struct mm_keyreg *reg)
{
	char buf[16];

	for (size_t i = 0; i < sizeof named_keys / sizeof *named_keys; i++)
		mm_key_intern(reg, named_keys[i], MM_KEY_REAL);
	for (int i = 0; i <= 9; i++) {
		snprintf(buf, sizeof buf, "numpad%d", i);
		mm_key_intern(reg, buf, MM_KEY_REAL);
	}
	for (int i = 1; i <= 24; i++) {
		snprintf(buf, sizeof buf, "f%d", i);
		mm_key_intern(reg, buf, MM_KEY_REAL);
	}
	/* Letters, digits, and layout punctuation as single-character keys. */
	for (int c = '!'; c <= '~'; c++) {
		buf[0] = (char)c;
		buf[1] = 0;
		mm_key_intern(reg, buf, MM_KEY_REAL);
	}
	for (size_t i = 0;
	     i < sizeof builtin_virtual_keys / sizeof *builtin_virtual_keys;
	     i++)
		mm_key_intern(reg, builtin_virtual_keys[i], MM_KEY_VIRTUAL);
}

/* ---------------------------------------------------------------- aliases */

/* A raw key-alias or screen-alias definition, before reference expansion. */
struct rawalias {
	char *name;
	char *tokens;
	int layout_specific;
	int state; /* 0 unresolved, 1 resolving, 2 done */
};

static struct rawalias *rawalias_find(struct rawalias *v, size_t n,
				      const char *name)
{
	for (size_t i = 0; i < n; i++)
		if (!strcmp(v[i].name, name))
			return &v[i];
	return NULL;
}

static void rawalias_add(struct rawalias **v, size_t *n, const char *name,
			 const char *tokens, int layout_specific)
{
	struct rawalias *a = rawalias_find(*v, *n, name);

	if (a) {
		/* Layout-less tokens win; otherwise first definition wins. */
		if (a->layout_specific && !layout_specific) {
			free(a->tokens);
			a->tokens = xstrdup(tokens);
			a->layout_specific = 0;
		}
		return;
	}
	*v = realloc(*v, (*n + 1) * sizeof(**v));
	a = &(*v)[(*n)++];
	a->name = xstrdup(name);
	a->tokens = xstrdup(tokens);
	a->layout_specific = layout_specific;
	a->state = 0;
}

static void rawalias_free(struct rawalias *v, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		free(v[i].name);
		free(v[i].tokens);
	}
	free(v);
}

static struct mm_alias *push_alias(struct mm_aliases *aliases,
				   const char *name)
{
	struct mm_alias *a;

	aliases->v = realloc(aliases->v,
			     (aliases->n + 1) * sizeof(*aliases->v));
	a = &aliases->v[aliases->n++];
	memset(a, 0, sizeof *a);
	strcpy(a->name, name);
	return a;
}

/* A screen filter is <width>x<height>-<scale>%, e.g. 1920x1080-125%. */
static int is_screen_filter(const char *s)
{
	const char *p = s;

	if (!isdigit((unsigned char)*p))
		return 0;
	while (isdigit((unsigned char)*p))
		p++;
	if (*p++ != 'x' || !isdigit((unsigned char)*p))
		return 0;
	while (isdigit((unsigned char)*p))
		p++;
	if (*p++ != '-' || !isdigit((unsigned char)*p))
		return 0;
	while (isdigit((unsigned char)*p))
		p++;
	return p[0] == '%' && !p[1];
}

/*
 * Resolves one alias definition depth-first: a token naming another
 * definition expands to that alias's members; otherwise it must be a
 * known key (screen aliases intern filter tokens as virtual keys).
 */
static int resolve_alias(struct mm_config *cfg, struct rawalias *defs,
			 size_t ndefs, struct rawalias *def, int screen,
			 char *err, size_t errsz)
{
	struct mm_alias *out;
	char *tokens, *tok, *save = NULL;
	int rc = 0;

	if (def->state == 2)
		return 0;
	if (def->state == 1)
		return fail(err, errsz,
			    "Cycle detected in %s alias references: %s",
			    screen ? "screen" : "key", def->name);
	def->state = 1;

	if (strlen(def->name) >= MM_MAX_NAME)
		return fail(err, errsz, "Alias name too long: %s", def->name);
	if (mm_alias_lookup(&cfg->aliases, def->name))
		return fail(err, errsz,
			    "Screen alias %s collides with a key alias name",
			    def->name);

	tokens = xstrdup(def->tokens);
	for (tok = strtok_r(tokens, " \t", &save); tok && !rc;
	     tok = strtok_r(NULL, " \t", &save)) {
		struct rawalias *ref = rawalias_find(defs, ndefs, tok);
		struct mm_alias *sub;

		if (ref && ref != def) {
			rc = resolve_alias(cfg, defs, ndefs, ref, screen, err,
					   errsz);
			continue;
		}
		if (ref == def) {
			rc = fail(err, errsz,
				  "Cycle detected in alias references: %s",
				  def->name);
			continue;
		}
		sub = mm_alias_lookup(&cfg->aliases, tok);
		if (sub)
			continue;
		if (mm_key_lookup(&cfg->reg, tok) < 0) {
			if (screen && is_screen_filter(tok))
				mm_key_intern(&cfg->reg, tok, MM_KEY_VIRTUAL);
			else
				rc = fail(err, errsz,
					  "[%s-alias.%s] unknown %s: %s",
					  screen ? "screen" : "key", def->name,
					  screen ? "screen filter" : "key or alias",
					  tok);
		}
	}
	free(tokens);
	if (rc)
		return rc;

	/*
	 * Members resolve now that every referenced alias exists. The
	 * aliases array may have grown during recursion, so the alias
	 * itself is pushed last.
	 */
	out = push_alias(&cfg->aliases, def->name);
	tokens = xstrdup(def->tokens);
	for (tok = strtok_r(tokens, " \t", &save); tok;
	     tok = strtok_r(NULL, " \t", &save)) {
		struct mm_alias *sub = mm_alias_lookup(&cfg->aliases, tok);

		if (sub && sub != out) {
			for (size_t i = 0; i < sub->n_members &&
					   out->n_members < MM_MAX_KEYS;
			     i++) {
				mm_keyset_add(&out->keys, sub->members[i]);
				out->members[out->n_members++] =
				    sub->members[i];
			}
			continue;
		}
		int key = mm_key_lookup(&cfg->reg, tok);
		if (out->n_members < MM_MAX_KEYS) {
			mm_keyset_add(&out->keys, key);
			out->members[out->n_members++] = key;
		}
	}
	free(tokens);

	def->state = 2;
	return 0;
}

static void app_alias_add(struct mm_config *cfg, const char *name,
			  const char *val)
{
	struct mm_app_alias *a;
	const char *p = val;

	cfg->app_aliases = realloc(cfg->app_aliases,
				   (cfg->n_app_aliases + 1) *
				       sizeof(*cfg->app_aliases));
	a = &cfg->app_aliases[cfg->n_app_aliases++];
	memset(a, 0, sizeof *a);
	a->name = xstrdup(name);

	/* Quoted (may contain spaces) or bare executable names. */
	while (*p) {
		const char *start, *end;

		while (isspace((unsigned char)*p))
			p++;
		if (!*p)
			break;
		if (*p == '"') {
			start = ++p;
			end = strchr(p, '"');
			if (!end)
				end = p + strlen(p);
			p = *end ? end + 1 : end;
		} else {
			start = p;
			while (*p && !isspace((unsigned char)*p))
				p++;
			end = p;
		}
		a->apps = realloc(a->apps, (a->n_apps + 1) * sizeof(char *));
		a->apps[a->n_apps++] = trim_dup(start, end - start);
	}
}

/* ----------------------------------------------------- conditional values */

static void propval_free(struct mm_propval *pv)
{
	free(pv->raw);
	free(pv->dflt);
	for (size_t i = 0; i < pv->n_branches; i++) {
		free(pv->branches[i].combo_str);
		free(pv->branches[i].remap);
		free(pv->branches[i].value);
		mm_combolist_free(&pv->branches[i].combos);
	}
	free(pv->branches);
	memset(pv, 0, sizeof *pv);
}

/* Finds " -> " arrows; not brace-guarded, matching the Java split. */
static const char *find_arrow(const char *s)
{
	return strstr(s, "->");
}

static int propval_parse_segment(struct mm_config *cfg, const char *key,
				 const char *seg, struct mm_propval *pv,
				 char *err, size_t errsz)
{
	const char *a1 = find_arrow(seg);

	if (!a1) {
		if (pv->dflt) {
			fail(err, errsz,
			     "[%s] Multiple default values in combo property: %s",
			     key, pv->raw);
			return -1;
		}
		pv->dflt = trim_dup(seg, strlen(seg));
		return 0;
	}

	struct mm_branch b;
	const char *a2 = find_arrow(a1 + 2);
	struct mm_parse_ctx ctx = {&cfg->reg, &cfg->aliases, {0}};

	memset(&b, 0, sizeof b);
	b.combo_str = trim_dup(seg, a1 - seg);
	if (a2) {
		b.remap = trim_dup(a1 + 2, a2 - (a1 + 2));
		b.value = trim_dup(a2 + 2, strlen(a2 + 2));
	} else {
		b.value = trim_dup(a1 + 2, strlen(a1 + 2));
	}

	if (mm_parse_combolist(&ctx, b.combo_str, &b.combos) < 0) {
		fail(err, errsz, "[%s] %s", key, ctx.err);
		free(b.combo_str);
		free(b.remap);
		free(b.value);
		return -1;
	}

	pv->branches = realloc(pv->branches,
			       (pv->n_branches + 1) * sizeof(b));
	pv->branches[pv->n_branches++] = b;
	return 0;
}

/*
 * Splits "dflt | combo -> value | ..." on top-level '|' (brace-depth
 * aware). A value with no "->" anywhere is stored whole as the default.
 */
static int propval_parse(struct mm_config *cfg, const char *key,
			 const char *raw, struct mm_propval *pv, char *err,
			 size_t errsz)
{
	int depth = 0;
	const char *start = raw;

	memset(pv, 0, sizeof *pv);
	pv->raw = xstrdup(raw);

	if (!find_arrow(raw)) {
		pv->dflt = xstrdup(raw);
		return 0;
	}

	for (const char *p = raw;; p++) {
		if (*p == '{')
			depth++;
		else if (*p == '}')
			depth--;
		if (*p == 0 || (*p == '|' && depth == 0)) {
			char *seg = trim_dup(start, p - start);
			int rc = propval_parse_segment(cfg, key, seg, pv, err,
						       errsz);
			free(seg);
			if (rc < 0) {
				propval_free(pv);
				return -1;
			}
			start = p + 1;
		}
		if (!*p)
			break;
	}
	return 0;
}

static void propval_copy(struct mm_config *cfg, struct mm_propval *dst,
			 const struct mm_propval *src)
{
	memset(dst, 0, sizeof *dst);
	dst->raw = xstrdup(src->raw);
	dst->dflt = src->dflt ? xstrdup(src->dflt) : NULL;
	for (size_t i = 0; i < src->n_branches; i++) {
		const struct mm_branch *b = &src->branches[i];
		struct mm_branch c;
		struct mm_parse_ctx ctx = {&cfg->reg, &cfg->aliases, {0}};

		memset(&c, 0, sizeof c);
		c.combo_str = xstrdup(b->combo_str);
		c.remap = b->remap ? xstrdup(b->remap) : NULL;
		c.value = xstrdup(b->value);
		/* Already parsed once in the parent; cannot fail. */
		mm_parse_combolist(&ctx, c.combo_str, &c.combos);
		dst->branches = realloc(dst->branches,
					(dst->n_branches + 1) * sizeof(c));
		dst->branches[dst->n_branches++] = c;
	}
}

/* ------------------------------------------------------------------ modes */

static const struct {
	const char *name;
	enum mm_cfgcmd_kind kind;
} cmd_kinds[] = {
    {"to", MM_CFG_TO},
    {"press", MM_CFG_PRESS},
    {"release", MM_CFG_RELEASE},
    {"start-move", MM_CFG_START_MOVE},
    {"stop-move", MM_CFG_STOP_MOVE},
    {"start-wheel", MM_CFG_START_WHEEL},
    {"stop-wheel", MM_CFG_STOP_WHEEL},
    {"toggle", MM_CFG_TOGGLE},
    {"snap", MM_CFG_SNAP},
    {"macro", MM_CFG_MACRO},
    {"break-combo-preparation", MM_CFG_BREAK_COMBO_PREPARATION},
    {"shrink-grid", MM_CFG_SHRINK_GRID},
    {"move-grid", MM_CFG_MOVE_GRID},
    {"move-to-grid-center", MM_CFG_MOVE_TO_GRID_CENTER},
    {"move-to-last-selected-hint", MM_CFG_MOVE_TO_LAST_SELECTED_HINT},
    {"set-variable", MM_CFG_SET_VARIABLE},
    {"unset-variable", MM_CFG_UNSET_VARIABLE},
    {"reset-variables", MM_CFG_RESET_VARIABLES},
};

/* Kinds written without an argument segment, like break-combo-preparation. */
static int kind_no_arg(enum mm_cfgcmd_kind kind)
{
	return kind == MM_CFG_BREAK_COMBO_PREPARATION ||
	       kind == MM_CFG_MOVE_TO_GRID_CENTER ||
	       kind == MM_CFG_MOVE_TO_LAST_SELECTED_HINT ||
	       kind == MM_CFG_RESET_VARIABLES;
}

/* <mode>.position-history.<command>=combo */
static int history_kind_of(const char *subkey)
{
	if (!strcmp(subkey, "save-position"))
		return MM_CFG_SAVE_POSITION;
	if (!strcmp(subkey, "unsave-position"))
		return MM_CFG_UNSAVE_POSITION;
	if (!strcmp(subkey, "clear"))
		return MM_CFG_CLEAR_POSITIONS;
	if (!strcmp(subkey, "cycle-next"))
		return MM_CFG_CYCLE_NEXT_POSITION;
	if (!strcmp(subkey, "cycle-previous"))
		return MM_CFG_CYCLE_PREVIOUS_POSITION;
	return -1;
}

static int cmd_kind_of(const char *section)
{
	for (size_t i = 0; i < sizeof cmd_kinds / sizeof *cmd_kinds; i++)
		if (!strcmp(cmd_kinds[i].name, section))
			return (int)cmd_kinds[i].kind;
	return -1;
}

/* Sections whose sub-key-less form must be a property reference. */
static const char *const strict_ref_sections[] = {
    "mouse", "wheel", "grid", "hint", "indicator", "zoom", "hide-cursor",
};

static int is_strict_ref_section(const char *section)
{
	for (size_t i = 0;
	     i < sizeof strict_ref_sections / sizeof *strict_ref_sections; i++)
		if (!strcmp(strict_ref_sections[i], section))
			return 1;
	return 0;
}

static size_t mode_index(struct mm_config *cfg, const char *name)
{
	for (size_t i = 0; i < cfg->n_modes; i++)
		if (!strcmp(cfg->modes[i].name, name))
			return i;

	struct mm_mode *m;

	cfg->modes = realloc(cfg->modes,
			     (cfg->n_modes + 1) * sizeof(*cfg->modes));
	m = &cfg->modes[cfg->n_modes];
	memset(m, 0, sizeof *m);
	m->name = xstrdup(name);
	m->push_mode_to_history_stack = -1;
	m->stop_commands_from_previous_mode = -1;
	m->timeout.enabled = -1;
	m->timeout.ms = -1;
	m->timeout.only_if_idle = -1;
	return cfg->n_modes++;
}

static struct mm_mode *mode_find(struct mm_config *cfg, const char *name)
{
	for (size_t i = 0; i < cfg->n_modes; i++)
		if (!strcmp(cfg->modes[i].name, name))
			return &cfg->modes[i];
	return NULL;
}

static void mode_set_prop(struct mm_mode *m, const char *prop)
{
	for (size_t i = 0; i < m->n_set_props; i++)
		if (!strcmp(m->set_props[i], prop))
			return;
	m->set_props = realloc(m->set_props,
			       (m->n_set_props + 1) * sizeof(char *));
	m->set_props[m->n_set_props++] = xstrdup(prop);
}

static const char *mode_ref_parent(const struct mm_mode *m, const char *prop)
{
	for (size_t i = 0; i < m->n_refs; i++)
		if (!strcmp(m->refs[i].prop, prop))
			return m->refs[i].parent;
	return NULL;
}

/*
 * Handles "<mode>.<prop chain>=<parent mode>.<same prop chain>": records
 * the parent so resolution copies what this mode leaves unset. Returns 1
 * when the value was a reference, 0 when not, -1 on error.
 */
static int try_prop_reference(struct mm_config *cfg, size_t mi,
			      const char *key, const char *section,
			      const char *val, char *err, size_t errsz)
{
	struct mm_mode *m = &cfg->modes[mi];
	const char *suffix = strchr(key, '.');
	const char *dot;

	if (!str_ends_with(val, suffix))
		return 0;

	dot = strchr(val, '.');

	char *parent = trim_dup(val, dot - val);

	if (!strcmp(parent, m->name)) {
		fail(err, errsz,
		     "Invalid property reference %s=%s: a property cannot reference itself",
		     key, val);
		free(parent);
		return -1;
	}
	m->refs = realloc(m->refs, (m->n_refs + 1) * sizeof(*m->refs));
	m->refs[m->n_refs].prop = xstrdup(section);
	m->refs[m->n_refs].parent = parent;
	m->n_refs++;
	return 1;
}

struct parser {
	struct mm_config *cfg;
	char *err;
	size_t errsz;
	char **mode_refs; /* every referenced mode name, for existence check */
	size_t n_mode_refs;
};

static void track_mode_ref(struct parser *p, const char *name)
{
	p->mode_refs = realloc(p->mode_refs,
			       (p->n_mode_refs + 1) * sizeof(char *));
	p->mode_refs[p->n_mode_refs++] = xstrdup(name);
}

/* Abstract modes (leading '_') can be extended but never switched to. */
static int check_mode_reference(struct parser *p, const char *key,
				const char *name)
{
	if (name[0] == '_')
		return fail(p->err, p->errsz,
			    "[%s] Referencing an abstract mode (a mode starting with _) is not allowed: %s",
			    key, name);
	track_mode_ref(p, name);
	return 0;
}

static int parse_bool(const char *val)
{
	return !strcasecmp(val, "true");
}

/*
 * Boolean and string mode properties still accept conditional values;
 * only the default lands in the typed field, and the branches are
 * validated then dropped (runtime mutation is outside this module).
 */
static int scalar_value(struct parser *p, const char *key, const char *val,
			char **out)
{
	struct mm_propval pv;

	*out = NULL;
	if (propval_parse(p->cfg, key, val, &pv, p->err, p->errsz) < 0)
		return -1;
	if (pv.dflt)
		*out = xstrdup(pv.dflt);
	propval_free(&pv);
	return 0;
}

static struct mm_cmd *mode_cmd(struct mm_mode *m, enum mm_cfgcmd_kind kind,
			       const char *arg)
{
	for (size_t i = 0; i < m->n_cmds; i++) {
		struct mm_cmd *c = &m->cmds[i];
		if (c->kind != kind)
			continue;
		if (!arg && !c->arg)
			return c;
		if (arg && c->arg && !strcmp(arg, c->arg))
			return c;
	}
	return NULL;
}

static int add_cmd(struct parser *p, size_t mi, const char *key,
		   enum mm_cfgcmd_kind kind, const char *arg, const char *val)
{
	struct mm_cmd c;
	struct mm_parse_ctx ctx = {&p->cfg->reg, &p->cfg->aliases, {0}};

	memset(&c, 0, sizeof c);
	c.kind = kind;
	c.arg = arg ? xstrdup(arg) : NULL;
	c.value = xstrdup(val);

	if (kind == MM_CFG_MACRO) {
		const char *a1 = find_arrow(val);
		const char *a2 = a1 ? find_arrow(a1 + 2) : NULL;
		const char *a3 = a2 ? find_arrow(a2 + 2) : NULL;

		if (!a1 || a3) {
			fail(p->err, p->errsz, "[%s] Invalid macro: %s", key,
			     val);
			goto err;
		}
		c.combo_str = trim_dup(val, a1 - val);
		if (a2) {
			c.remap = trim_dup(a1 + 2, a2 - (a1 + 2));
			c.payload = trim_dup(a2 + 2, strlen(a2 + 2));
		} else {
			c.payload = trim_dup(a1 + 2, strlen(a1 + 2));
		}
	} else {
		c.combo_str = xstrdup(val);
	}

	if (mm_parse_combolist(&ctx, c.combo_str, &c.combos) < 0) {
		fail(p->err, p->errsz, "[%s] %s", key, ctx.err);
		goto err;
	}

	struct mm_mode *m = &p->cfg->modes[mi];

	m->cmds = realloc(m->cmds, (m->n_cmds + 1) * sizeof(c));
	m->cmds[m->n_cmds++] = c;
	return 0;

err:
	free(c.arg);
	free(c.value);
	free(c.combo_str);
	free(c.remap);
	free(c.payload);
	return -1;
}

static void cmd_copy(struct mm_config *cfg, struct mm_cmd *dst,
		     const struct mm_cmd *src)
{
	struct mm_parse_ctx ctx = {&cfg->reg, &cfg->aliases, {0}};

	memset(dst, 0, sizeof *dst);
	dst->kind = src->kind;
	dst->arg = src->arg ? xstrdup(src->arg) : NULL;
	dst->value = xstrdup(src->value);
	dst->combo_str = xstrdup(src->combo_str);
	dst->payload = src->payload ? xstrdup(src->payload) : NULL;
	dst->remap = src->remap ? xstrdup(src->remap) : NULL;
	mm_parse_combolist(&ctx, dst->combo_str, &dst->combos);
}

static struct mm_bag *mode_bag(struct mm_mode *m, const char *section,
			       int create)
{
	if (!m)
		return NULL;
	for (size_t i = 0; i < m->n_bags; i++)
		if (!strcmp(m->bags[i].section, section))
			return &m->bags[i];
	if (!create)
		return NULL;
	m->bags = realloc(m->bags, (m->n_bags + 1) * sizeof(*m->bags));
	memset(&m->bags[m->n_bags], 0, sizeof(*m->bags));
	m->bags[m->n_bags].section = xstrdup(section);
	return &m->bags[m->n_bags++];
}

static struct mm_bag_entry *bag_entry(struct mm_bag *bag, const char *key)
{
	for (size_t i = 0; i < bag->n; i++)
		if (!strcmp(bag->v[i].key, key))
			return &bag->v[i];
	return NULL;
}

static int add_bag_entry(struct parser *p, size_t mi, const char *key,
			 const char *section, const char *subkey,
			 const char *val)
{
	struct mm_propval pv;

	if (propval_parse(p->cfg, key, val, &pv, p->err, p->errsz) < 0)
		return -1;

	struct mm_bag *bag = mode_bag(&p->cfg->modes[mi], section, 1);

	bag->v = realloc(bag->v, (bag->n + 1) * sizeof(*bag->v));
	bag->v[bag->n].key = xstrdup(subkey);
	bag->v[bag->n].val = pv;
	bag->n++;
	return 0;
}

static int parse_timeout_prop(struct parser *p, size_t mi, const char *key,
			      const char *subkey, const char *val)
{
	struct mm_timeout *t = &p->cfg->modes[mi].timeout;
	char *v = NULL;

	if (scalar_value(p, key, val, &v) < 0)
		return -1;
	if (!v)
		return 0;

	/* Giving any timeout property implies the timeout is enabled. */
	if (t->enabled == -1)
		t->enabled = 1;

	int rc = 0;

	if (!strcmp(subkey, "enabled")) {
		t->enabled = parse_bool(v);
	} else if (!strcmp(subkey, "duration-millis")) {
		t->ms = atol(v);
	} else if (!strcmp(subkey, "mode")) {
		rc = check_mode_reference(p, key, v);
		if (rc == 0) {
			free(t->mode);
			t->mode = xstrdup(v);
		}
	} else if (!strcmp(subkey, "only-if-idle")) {
		t->only_if_idle = parse_bool(v);
	} else {
		rc = fail(p->err, p->errsz, "Invalid timeout property key %s",
			  key);
	}
	free(v);
	return rc;
}

static int valid_arg(enum mm_cfgcmd_kind kind, const char *arg)
{
	switch (kind) {
	case MM_CFG_PRESS:
	case MM_CFG_RELEASE:
	case MM_CFG_TOGGLE:
		return !strcmp(arg, "left") || !strcmp(arg, "middle") ||
		       !strcmp(arg, "right");
	case MM_CFG_START_MOVE:
	case MM_CFG_STOP_MOVE:
	case MM_CFG_START_WHEEL:
	case MM_CFG_STOP_WHEEL:
	case MM_CFG_SNAP:
	case MM_CFG_SHRINK_GRID:
	case MM_CFG_MOVE_GRID:
		return !strcmp(arg, "up") || !strcmp(arg, "down") ||
		       !strcmp(arg, "left") || !strcmp(arg, "right");
	default:
		return 1;
	}
}

static int parse_mode_line(struct parser *p, const char *key, const char *val)
{
	struct mm_config *cfg = p->cfg;
	char *segs[4] = {NULL, NULL, NULL, NULL};
	size_t nsegs = 0;
	const char *s = key;
	int rc = -1;

	for (const char *q = s;; q++) {
		if (*q == '.' || !*q) {
			if (nsegs == 4)
				goto ignore; /* deeper keys never match */
			segs[nsegs++] = trim_dup(s, q - s);
			s = q + 1;
			if (!*q)
				break;
		}
	}

	if (strlen(segs[0]) <= strlen("-mode") ||
	    !str_ends_with(segs[0], "-mode"))
		goto ignore;

	size_t mi = mode_index(cfg, segs[0]);
	struct mm_mode *m = &cfg->modes[mi];
	const char *section = segs[1];

	if (nsegs == 1) {
		/* a-mode=b-mode [c-mode ...]: whole-mode parents. */
		char *vals = xstrdup(val), *save = NULL;

		rc = 0;
		for (char *tok = strtok_r(vals, " \t", &save); tok && !rc;
		     tok = strtok_r(NULL, " \t", &save)) {
			if (!strcmp(tok, m->name)) {
				rc = fail(p->err, p->errsz,
					  "Invalid mode reference %s=%s: a mode cannot reference itself",
					  key, val);
				continue;
			}
			if (!str_ends_with(tok, "-mode")) {
				rc = fail(p->err, p->errsz,
					  "Invalid parent mode name %s: mode names should end with -mode",
					  tok);
				continue;
			}
			m->parents = realloc(m->parents,
					     (m->n_parents + 1) *
						 sizeof(char *));
			m->parents[m->n_parents++] = xstrdup(tok);
		}
		free(vals);
		goto out;
	}

	if (nsegs == 2) {
		rc = try_prop_reference(cfg, mi, key, section, val, p->err,
					p->errsz);
		if (rc < 0)
			goto out;
		if (rc == 1) {
			rc = 0;
			goto out;
		}
	}
	rc = -1;
	m = &cfg->modes[mi];
	mode_set_prop(m, section);

	if (!strcmp(section, "push-mode-to-history-stack") ||
	    !strcmp(section, "stop-commands-from-previous-mode")) {
		char *v = NULL;

		if (nsegs > 2) {
			rc = fail(p->err, p->errsz, "Invalid property key %s",
				  key);
			goto out;
		}
		if (scalar_value(p, key, val, &v) < 0)
			goto out;
		if (v) {
			if (section[0] == 'p')
				m->push_mode_to_history_stack = parse_bool(v);
			else
				m->stop_commands_from_previous_mode =
				    parse_bool(v);
			free(v);
		}
		rc = 0;
	} else if (!strcmp(section, "mode-after-unhandled-key-press")) {
		char *v = NULL;

		if (nsegs > 2) {
			rc = fail(p->err, p->errsz, "Invalid property key %s",
				  key);
			goto out;
		}
		if (scalar_value(p, key, val, &v) < 0)
			goto out;
		if (v) {
			if (check_mode_reference(p, key, v) < 0) {
				free(v);
				goto out;
			}
			free(m->mode_after_unhandled_key_press);
			m->mode_after_unhandled_key_press = v;
		}
		rc = 0;
	} else if (!strcmp(section, "timeout")) {
		if (nsegs == 2) {
			rc = fail(p->err, p->errsz,
				  "Invalid property reference %s=%s: expected %s=<reference mode>.timeout",
				  key, val, key);
			goto out;
		}
		rc = parse_timeout_prop(p, mi, key, segs[2], val);
	} else if (cmd_kind_of(section) >= 0) {
		enum mm_cfgcmd_kind kind = (enum mm_cfgcmd_kind)cmd_kind_of(section);

		if (kind_no_arg(kind)) {
			if (nsegs > 2) {
				rc = fail(p->err, p->errsz,
					  "Invalid property key %s", key);
				goto out;
			}
			rc = add_cmd(p, mi, key, kind, NULL, val);
			goto out;
		}
		if (nsegs == 2) {
			rc = fail(p->err, p->errsz,
				  "Invalid property reference %s=%s: expected %s=<reference mode>.%s",
				  key, val, key, section);
			goto out;
		}
		if (!valid_arg(kind, segs[2])) {
			rc = fail(p->err, p->errsz,
				  "Invalid %s property key %s", section, key);
			goto out;
		}
		if (kind == MM_CFG_TO &&
		    strcmp(segs[2], MM_RESERVED_MODE) != 0 &&
		    check_mode_reference(p, key, segs[2]) < 0)
			goto out;
		rc = add_cmd(p, mi, key, kind, segs[2], val);
	} else if (!strcmp(section, "position-history") && nsegs == 3 &&
		   history_kind_of(segs[2]) >= 0) {
		rc = add_cmd(p, mi, key,
			     (enum mm_cfgcmd_kind)history_kind_of(segs[2]),
			     section, val);
	} else {
		/* Opaque per-section property bag. */
		if (nsegs == 2 && is_strict_ref_section(section)) {
			rc = fail(p->err, p->errsz,
				  "Invalid property reference %s=%s: expected %s=<reference mode>.%s",
				  key, val, key, section);
			goto out;
		}
		char subkey[256] = "";

		if (nsegs >= 3)
			snprintf(subkey, sizeof subkey, "%s%s%s", segs[2],
				 nsegs == 4 ? "." : "",
				 nsegs == 4 ? segs[3] : "");
		rc = add_bag_entry(p, mi, key, section, subkey, val);
	}
	goto out;

ignore:
	rc = 0;
out:
	for (size_t i = 0; i < nsegs; i++)
		free(segs[i]);
	return rc;
}

/* --------------------------------------------------- extends resolution */

/* Parent fills what the child leaves unset. */
static void fill_scalar(struct mm_mode *child, const struct mm_mode *parent,
			const char *prop)
{
	if (!strcmp(prop, "push-mode-to-history-stack")) {
		if (child->push_mode_to_history_stack == -1)
			child->push_mode_to_history_stack =
			    parent->push_mode_to_history_stack;
	} else if (!strcmp(prop, "stop-commands-from-previous-mode")) {
		if (child->stop_commands_from_previous_mode == -1)
			child->stop_commands_from_previous_mode =
			    parent->stop_commands_from_previous_mode;
	} else if (!strcmp(prop, "mode-after-unhandled-key-press")) {
		if (!child->mode_after_unhandled_key_press &&
		    parent->mode_after_unhandled_key_press)
			child->mode_after_unhandled_key_press =
			    xstrdup(parent->mode_after_unhandled_key_press);
	} else if (!strcmp(prop, "timeout")) {
		if (child->timeout.enabled == -1)
			child->timeout.enabled = parent->timeout.enabled;
		if (child->timeout.ms == -1)
			child->timeout.ms = parent->timeout.ms;
		if (!child->timeout.mode && parent->timeout.mode)
			child->timeout.mode = xstrdup(parent->timeout.mode);
		if (child->timeout.only_if_idle == -1)
			child->timeout.only_if_idle =
			    parent->timeout.only_if_idle;
	}
}

static void fill_prop(struct mm_config *cfg, size_t child_idx,
		      size_t parent_idx, const char *prop)
{
	int kind = cmd_kind_of(prop);
	const struct mm_mode *parent = &cfg->modes[parent_idx];

	if (kind >= 0) {
		/*
		 * A child entry with the same kind and argument overrides
		 * the parent's; everything else is merged in.
		 */
		for (size_t i = 0; i < parent->n_cmds; i++) {
			const struct mm_cmd *pc = &parent->cmds[i];
			struct mm_mode *child = &cfg->modes[child_idx];
			struct mm_cmd copy;

			if (pc->kind != (enum mm_cfgcmd_kind)kind)
				continue;
			if (mode_cmd(child, pc->kind, pc->arg))
				continue;
			cmd_copy(cfg, &copy, pc);
			child->cmds = realloc(child->cmds,
					      (child->n_cmds + 1) *
						  sizeof(copy));
			child->cmds[child->n_cmds++] = copy;
		}
		return;
	}

	if (!strcmp(prop, "push-mode-to-history-stack") ||
	    !strcmp(prop, "stop-commands-from-previous-mode") ||
	    !strcmp(prop, "mode-after-unhandled-key-press") ||
	    !strcmp(prop, "timeout")) {
		fill_scalar(&cfg->modes[child_idx], parent, prop);
		return;
	}

	const struct mm_bag *pbag =
	    mode_bag((struct mm_mode *)parent, prop, 0);
	if (!pbag || !pbag->n)
		return;

	struct mm_bag *cbag = mode_bag(&cfg->modes[child_idx], prop, 1);

	for (size_t i = 0; i < pbag->n; i++) {
		if (bag_entry(cbag, pbag->v[i].key))
			continue;
		cbag->v = realloc(cbag->v, (cbag->n + 1) * sizeof(*cbag->v));
		cbag->v[cbag->n].key = xstrdup(pbag->v[i].key);
		propval_copy(cfg, &cbag->v[cbag->n].val, &pbag->v[i].val);
		cbag->n++;
	}
}

/*
 * Topological fill, like the Java parser: each (mode, property) node's
 * parents are either the explicitly referenced property or the same
 * property in each whole-mode parent, and a parent is filled before its
 * children so what it inherits reaches them.
 */
static int resolve_extends(struct mm_config *cfg, char *err, size_t errsz)
{
	/* Property name universe: fixed names plus every bag section. */
	char **props = NULL;
	size_t nprops = 0;
	static const char *const fixed[] = {
	    "push-mode-to-history-stack",
	    "stop-commands-from-previous-mode",
	    "mode-after-unhandled-key-press",
	    "timeout",
	};

	for (size_t i = 0; i < sizeof fixed / sizeof *fixed; i++) {
		props = realloc(props, (nprops + 1) * sizeof(char *));
		props[nprops++] = xstrdup(fixed[i]);
	}
	for (size_t i = 0; i < sizeof cmd_kinds / sizeof *cmd_kinds; i++) {
		props = realloc(props, (nprops + 1) * sizeof(char *));
		props[nprops++] = xstrdup(cmd_kinds[i].name);
	}
	for (size_t i = 0; i < cfg->n_modes; i++) {
		const struct mm_mode *m = &cfg->modes[i];

		/* Bag sections and referenced-only properties. */
		for (size_t j = 0; j < m->n_bags + m->n_refs; j++) {
			const char *s = j < m->n_bags
					    ? m->bags[j].section
					    : m->refs[j - m->n_bags].prop;
			size_t k;

			for (k = 0; k < nprops; k++)
				if (!strcmp(props[k], s))
					break;
			if (k == nprops) {
				props = realloc(props,
						(nprops + 1) * sizeof(char *));
				props[nprops++] = xstrdup(s);
			}
		}
	}

	size_t nnodes = cfg->n_modes * nprops;
	int *indeg = calloc(nnodes, sizeof(int));
	int *done = calloc(nnodes, sizeof(int));
	size_t *queue = malloc(nnodes * sizeof(size_t));
	size_t qh = 0, qt = 0;
	int rc = 0;

	/* node = mode * nprops + prop; parents recomputed on demand. */
	for (size_t m = 0; m < cfg->n_modes; m++)
		for (size_t p = 0; p < nprops; p++) {
			const char *ref =
			    mode_ref_parent(&cfg->modes[m], props[p]);
			if (ref)
				indeg[m * nprops + p] = 1;
			else
				indeg[m * nprops + p] =
				    (int)cfg->modes[m].n_parents;
		}

	for (size_t n = 0; n < nnodes; n++)
		if (!indeg[n])
			queue[qt++] = n;

	size_t processed = 0;

	while (qh < qt) {
		size_t n = queue[qh++];
		size_t m = n / nprops, p = n % nprops;
		const struct mm_mode *mode = &cfg->modes[m];
		const char *ref = mode_ref_parent(mode, props[p]);

		done[n] = 1;
		processed++;

		if (ref) {
			struct mm_mode *pm = mode_find(cfg, ref);
			if (pm)
				fill_prop(cfg, m, pm - cfg->modes, props[p]);
		} else {
			for (size_t i = 0; i < mode->n_parents; i++) {
				struct mm_mode *pm =
				    mode_find(cfg, mode->parents[i]);
				fill_prop(cfg, m, pm - cfg->modes, props[p]);
				mode = &cfg->modes[m];
			}
		}

		/*
		 * A finished node unblocks the same property in every mode
		 * that names this mode as its parent for it.
		 */
		for (size_t cm = 0; cm < cfg->n_modes; cm++) {
			const struct mm_mode *child = &cfg->modes[cm];
			const char *cref = mode_ref_parent(child, props[p]);
			int is_parent = 0;

			if (cref) {
				is_parent = !strcmp(cref, cfg->modes[m].name);
			} else {
				for (size_t i = 0; i < child->n_parents; i++)
					if (!strcmp(child->parents[i],
						    cfg->modes[m].name))
						is_parent++;
			}
			if (is_parent && !done[cm * nprops + p]) {
				indeg[cm * nprops + p] -= is_parent;
				if (indeg[cm * nprops + p] == 0)
					queue[qt++] = cm * nprops + p;
			}
		}
	}

	if (processed < nnodes) {
		for (size_t n = 0; n < nnodes; n++)
			if (!done[n]) {
				fail(err, errsz,
				     "Found property dependency cycle involving property key %s.%s",
				     cfg->modes[n / nprops].name,
				     props[n % nprops]);
				rc = -1;
				break;
			}
	}

	free(indeg);
	free(done);
	free(queue);
	for (size_t i = 0; i < nprops; i++)
		free(props[i]);
	free(props);
	return rc;
}

/* ------------------------------------------------------- reference checks */

static void collect_references(const struct mm_mode *m, char ***out,
			       size_t *nout)
{
	for (size_t i = 0; i < m->n_cmds; i++)
		if (m->cmds[i].kind == MM_CFG_TO) {
			*out = realloc(*out, (*nout + 1) * sizeof(char *));
			(*out)[(*nout)++] = xstrdup(m->cmds[i].arg);
		}
	if (m->mode_after_unhandled_key_press) {
		*out = realloc(*out, (*nout + 1) * sizeof(char *));
		(*out)[(*nout)++] = xstrdup(m->mode_after_unhandled_key_press);
	}
	if (m->timeout.mode) {
		*out = realloc(*out, (*nout + 1) * sizeof(char *));
		(*out)[(*nout)++] = xstrdup(m->timeout.mode);
	}

	const struct mm_bag *hint = mode_bag((struct mm_mode *)m, "hint", 0);
	if (hint) {
		const struct mm_bag_entry *e =
		    bag_entry((struct mm_bag *)hint, "mode-after-selection");
		if (e && e->val.dflt) {
			*out = realloc(*out, (*nout + 1) * sizeof(char *));
			(*out)[(*nout)++] = xstrdup(e->val.dflt);
		}
	}
}

/*
 * Modes not reachable from idle-mode through mode references are dead
 * configuration, unless named as abstract with a leading '_'.
 */
static int check_reachability(struct mm_config *cfg, char *err, size_t errsz)
{
	int *reached = calloc(cfg->n_modes, sizeof(int));
	size_t *stack = malloc(cfg->n_modes * sizeof(size_t));
	size_t nstack = 0;
	struct mm_mode *idle = mode_find(cfg, MM_IDLE_MODE);
	int rc = 0;

	reached[idle - cfg->modes] = 1;
	stack[nstack++] = idle - cfg->modes;
	while (nstack) {
		size_t mi = stack[--nstack];
		char **refs = NULL;
		size_t nrefs = 0;

		collect_references(&cfg->modes[mi], &refs, &nrefs);
		for (size_t i = 0; i < nrefs; i++) {
			struct mm_mode *t = mode_find(cfg, refs[i]);

			if (t && !reached[t - cfg->modes]) {
				reached[t - cfg->modes] = 1;
				stack[nstack++] = t - cfg->modes;
			}
			free(refs[i]);
		}
		free(refs);
	}

	if (cfg->n_modes > 1) {
		for (size_t i = 0; i < cfg->n_modes && !rc; i++)
			if (!reached[i] && cfg->modes[i].name[0] != '_')
				rc = fail(err, errsz,
					  "Mode %s is not referenced anywhere, if this is an abstract mode then its name should start with _",
					  cfg->modes[i].name);
	}

	free(reached);
	free(stack);
	return rc;
}

/* ------------------------------------------------------------- main parse */

static int parse_globals(struct parser *p, const struct pline *lines,
			 size_t n)
{
	struct mm_config *cfg = p->cfg;
	struct rawalias *keydefs = NULL, *screendefs = NULL;
	size_t nkeydefs = 0, nscreendefs = 0;
	int rc = 0;

	/* Virtual keys first: aliases and combos may name them. */
	for (size_t i = 0; i < n && !rc; i++) {
		const char *key = lines[i].key, *val = lines[i].val;

		if (!strncmp(key, "virtual-key.", 12)) {
			const char *name = key + 12;

			if (strcmp(val, "pressed") &&
			    strcmp(val, "released")) {
				rc = fail(p->err, p->errsz,
					  "Invalid virtual key state %s=%s: expected pressed or released",
					  key, val);
				continue;
			}
			int id = mm_key_intern(&cfg->reg, name,
					       MM_KEY_VIRTUAL);
			if (id < 0) {
				rc = fail(p->err, p->errsz,
					  "Too many keys or name too long: %s",
					  name);
				continue;
			}
			if (!strcmp(val, "pressed")) {
				cfg->initially_pressed = realloc(
				    cfg->initially_pressed,
				    (cfg->n_initially_pressed + 1) *
					sizeof(int));
				cfg->initially_pressed
				    [cfg->n_initially_pressed++] = id;
			}
		} else if (!strcmp(key, "virtual-keys")) {
			/* Deprecated: "+pressed -released bare" tokens. */
			char *vals = xstrdup(val), *save = NULL;

			for (char *tok = strtok_r(vals, " \t", &save); tok;
			     tok = strtok_r(NULL, " \t", &save)) {
				int pressed = tok[0] == '+';
				const char *name =
				    (tok[0] == '+' || tok[0] == '-') ? tok + 1
								     : tok;
				int id = mm_key_intern(&cfg->reg, name,
						       MM_KEY_VIRTUAL);
				if (pressed && id >= 0) {
					cfg->initially_pressed = realloc(
					    cfg->initially_pressed,
					    (cfg->n_initially_pressed + 1) *
						sizeof(int));
					cfg->initially_pressed
					    [cfg->n_initially_pressed++] = id;
				}
			}
			free(vals);
		}
	}

	for (size_t i = 0; i < n && !rc; i++) {
		const char *key = lines[i].key, *val = lines[i].val;

		if (!strncmp(key, "key-alias.", 10)) {
			/* key-alias.NAME or key-alias.NAME.<layout> */
			const char *name = key + 10;
			const char *dot = strchr(name, '.');
			char *base = dot ? trim_dup(name, dot - name)
					 : xstrdup(name);

			if (!base[0] || (dot && strchr(dot + 1, '.')))
				rc = fail(p->err, p->errsz,
					  "Invalid key-alias property key %s",
					  key);
			else
				rawalias_add(&keydefs, &nkeydefs, base, val,
					     dot != NULL);
			free(base);
		} else if (!strncmp(key, "screen-alias.", 13)) {
			rawalias_add(&screendefs, &nscreendefs, key + 13, val,
				     0);
		} else if (!strncmp(key, "app-alias.", 10)) {
			app_alias_add(cfg, key + 10, val);
		} else if (!strcmp(key,
				   "default-combo-move-duration-millis")) {
			const char *dash = strchr(val, '-');

			if (!dash || !isdigit((unsigned char)val[0]) ||
			    !isdigit((unsigned char)dash[1])) {
				rc = fail(p->err, p->errsz,
					  "Invalid property value in %s=%s: expected <min millis>-<max millis>",
					  key, val);
				continue;
			}
			cfg->default_move_duration.min_ms = atol(val);
			cfg->default_move_duration.max_ms = atol(dash + 1);
		}
	}

	/* Screen aliases resolve first; key aliases may not name them. */
	for (size_t i = 0; i < nscreendefs && !rc; i++)
		rc = resolve_alias(cfg, screendefs, nscreendefs,
				   &screendefs[i], 1, p->err, p->errsz);
	for (size_t i = 0; i < nkeydefs && !rc; i++)
		rc = resolve_alias(cfg, keydefs, nkeydefs, &keydefs[i], 0,
				   p->err, p->errsz);

	rawalias_free(keydefs, nkeydefs);
	rawalias_free(screendefs, nscreendefs);
	return rc;
}

static int consumed_elsewhere(const char *key)
{
	static const char *const exact[] = {
	    "virtual-keys",
	    "default-combo-move-duration-millis",
	    "logging.level",
	    "logging.redact-keys",
	    "logging.key-redaction",
	    "logging.to-file",
	    "log-last-key-events-on-exit",
	    "hide-console",
	    "keyboard-layout",
	    "forced-active-keyboard-layout",
	    "configuration-keyboard-layout",
	};
	static const char *const prefix[] = {
	    "virtual-key.", "key-alias.", "app-alias.",
	    "screen-alias.", "variable.",
	};

	for (size_t i = 0; i < sizeof exact / sizeof *exact; i++)
		if (!strcmp(key, exact[i]))
			return 1;
	for (size_t i = 0; i < sizeof prefix / sizeof *prefix; i++)
		if (!strncmp(key, prefix[i], strlen(prefix[i])))
			return 1;
	return 0;
}

static int parse_config(struct mm_config *cfg, char **logical, size_t nlogical,
			char *err, size_t errsz)
{
	struct pline *lines = NULL;
	size_t nlines = 0;
	struct parser p = {cfg, err, errsz, NULL, 0};
	int rc;

	memset(cfg, 0, sizeof *cfg);
	cfg->default_move_duration.min_ms = 0;
	cfg->default_move_duration.max_ms = -1;
	preload_keys(&cfg->reg);

	rc = split_plines(logical, nlogical, &lines, &nlines, err, errsz);
	if (rc == 0)
		rc = parse_globals(&p, lines, nlines);

	for (size_t i = 0; i < nlines && rc == 0; i++)
		if (!consumed_elsewhere(lines[i].key))
			rc = parse_mode_line(&p, lines[i].key, lines[i].val);

	/* Whole-mode parents and property reference targets must exist. */
	for (size_t i = 0; i < cfg->n_modes && rc == 0; i++) {
		const struct mm_mode *m = &cfg->modes[i];

		for (size_t j = 0; j < m->n_parents && rc == 0; j++)
			if (!mode_find(cfg, m->parents[j]))
				rc = fail(err, errsz,
					  "%s extends mode %s, which is not defined",
					  m->name, m->parents[j]);
		for (size_t j = 0; j < m->n_refs && rc == 0; j++)
			if (!mode_find(cfg, m->refs[j].parent))
				rc = fail(err, errsz,
					  "%s.%s references %s.%s, which is not defined",
					  m->name, m->refs[j].prop,
					  m->refs[j].parent, m->refs[j].prop);
	}

	for (size_t i = 0; i < p.n_mode_refs && rc == 0; i++)
		if (strcmp(p.mode_refs[i], MM_RESERVED_MODE) &&
		    !mode_find(cfg, p.mode_refs[i]))
			rc = fail(err, errsz, "Definition of mode %s is missing",
				  p.mode_refs[i]);

	struct mm_mode *idle = NULL;

	if (rc == 0) {
		idle = mode_find(cfg, MM_IDLE_MODE);
		if (!idle)
			rc = fail(err, errsz,
				  "Definition of mode " MM_IDLE_MODE
				  " is missing");
	}

	if (rc == 0) {
		if (idle->stop_commands_from_previous_mode == -1)
			idle->stop_commands_from_previous_mode = 1;
		rc = resolve_extends(cfg, err, errsz);
	}

	if (rc == 0) {
		for (size_t i = 0; i < cfg->n_modes; i++) {
			struct mm_mode *m = &cfg->modes[i];

			if (m->push_mode_to_history_stack == -1)
				m->push_mode_to_history_stack = 0;
			if (m->stop_commands_from_previous_mode == -1)
				m->stop_commands_from_previous_mode = 0;
			if (m->timeout.enabled == -1)
				m->timeout.enabled = 0;
			if (m->timeout.only_if_idle == -1)
				m->timeout.only_if_idle = 1;
			if (m->timeout.enabled &&
			    (m->timeout.ms < 0 || !m->timeout.mode)) {
				rc = fail(err, errsz,
					  "Definition of timeout for %s is incomplete: duration-millis and mode are required",
					  m->name);
				break;
			}
		}
	}

	if (rc == 0)
		rc = check_reachability(cfg, err, errsz);

	for (size_t i = 0; i < p.n_mode_refs; i++)
		free(p.mode_refs[i]);
	free(p.mode_refs);
	plines_free(lines, nlines);
	if (rc)
		mm_config_free(cfg);
	return rc;
}

/* -------------------------------------------------------------- public API */

int mm_config_parse_lines(const char *const *lines, size_t n,
			  struct mm_config *out, char *err, size_t errsz)
{
	char **logical;
	size_t nlogical;
	int rc;

	logical_lines(lines, n, &logical, &nlogical);
	rc = parse_config(out, logical, nlogical, err, errsz);
	for (size_t i = 0; i < nlogical; i++)
		free(logical[i]);
	free(logical);
	return rc;
}

int mm_config_parse_file(const char *path, struct mm_config *out, char *err,
			 size_t errsz)
{
	FILE *f = fopen(path, "r");
	char **raw = NULL;
	size_t nraw = 0;
	char buf[4096];
	int rc;

	if (!f)
		return fail(err, errsz, "Cannot open %s", path);
	while (fgets(buf, sizeof buf, f)) {
		buf[strcspn(buf, "\r\n")] = 0;
		raw = realloc(raw, (nraw + 1) * sizeof(char *));
		raw[nraw++] = xstrdup(buf);
	}
	fclose(f);

	rc = mm_config_parse_lines((const char *const *)raw, nraw, out, err,
				   errsz);
	for (size_t i = 0; i < nraw; i++)
		free(raw[i]);
	free(raw);
	return rc;
}

const struct mm_mode *mm_config_mode(const struct mm_config *cfg,
				     const char *name)
{
	return mode_find((struct mm_config *)cfg, name);
}

const struct mm_bag *mm_mode_bag(const struct mm_mode *mode,
				 const char *section)
{
	return mode_bag((struct mm_mode *)mode, section, 0);
}

const char *mm_bag_value(const struct mm_bag *bag, const char *key)
{
	const struct mm_bag_entry *e = bag_entry((struct mm_bag *)bag, key);
	return e ? e->val.raw : NULL;
}

const struct mm_propval *mm_bag_propval(const struct mm_bag *bag,
					const char *key)
{
	const struct mm_bag_entry *e = bag_entry((struct mm_bag *)bag, key);
	return e ? &e->val : NULL;
}

static void cmd_free(struct mm_cmd *c)
{
	free(c->arg);
	free(c->value);
	free(c->combo_str);
	free(c->payload);
	free(c->remap);
	mm_combolist_free(&c->combos);
}

static void mode_free(struct mm_mode *m)
{
	free(m->name);
	for (size_t i = 0; i < m->n_parents; i++)
		free(m->parents[i]);
	free(m->parents);
	free(m->mode_after_unhandled_key_press);
	free(m->timeout.mode);
	for (size_t i = 0; i < m->n_cmds; i++)
		cmd_free(&m->cmds[i]);
	free(m->cmds);
	for (size_t i = 0; i < m->n_bags; i++) {
		struct mm_bag *bag = &m->bags[i];

		free(bag->section);
		for (size_t j = 0; j < bag->n; j++) {
			free(bag->v[j].key);
			propval_free(&bag->v[j].val);
		}
		free(bag->v);
	}
	free(m->bags);
	for (size_t i = 0; i < m->n_refs; i++) {
		free(m->refs[i].prop);
		free(m->refs[i].parent);
	}
	free(m->refs);
	for (size_t i = 0; i < m->n_set_props; i++)
		free(m->set_props[i]);
	free(m->set_props);
}

void mm_config_free(struct mm_config *cfg)
{
	free(cfg->aliases.v);
	for (size_t i = 0; i < cfg->n_app_aliases; i++) {
		free(cfg->app_aliases[i].name);
		for (size_t j = 0; j < cfg->app_aliases[i].n_apps; j++)
			free(cfg->app_aliases[i].apps[j]);
		free(cfg->app_aliases[i].apps);
	}
	free(cfg->app_aliases);
	free(cfg->initially_pressed);
	for (size_t i = 0; i < cfg->n_modes; i++)
		mode_free(&cfg->modes[i]);
	free(cfg->modes);
	memset(cfg, 0, sizeof *cfg);
}
