#include "mm.h"

#include <string.h>
#include <stdio.h>

int mm_key_intern(struct mm_keyreg *reg, const char *name, enum mm_key_kind kind)
{
	int id = mm_key_lookup(reg, name);
	if (id >= 0)
		return id;

	if (reg->n >= MM_MAX_KEYS || strlen(name) >= MM_MAX_NAME)
		return -1;

	strcpy(reg->keys[reg->n].name, name);
	reg->keys[reg->n].kind = kind;

	return (int)reg->n++;
}

int mm_key_lookup(const struct mm_keyreg *reg, const char *name)
{
	for (size_t i = 0; i < reg->n; i++)
		if (!strcmp(reg->keys[i].name, name))
			return (int)i;
	return -1;
}

const char *mm_key_name(const struct mm_keyreg *reg, int key)
{
	if (key < 0 || (size_t)key >= reg->n)
		return NULL;
	return reg->keys[key].name;
}

struct mm_alias *mm_alias_lookup(const struct mm_aliases *aliases, const char *name)
{
	for (size_t i = 0; i < aliases->n; i++)
		if (!strcmp(aliases->v[i].name, name))
			return &aliases->v[i];
	return NULL;
}

struct mm_alias *mm_alias_add(struct mm_aliases *aliases, struct mm_keyreg *reg,
			      const char *name, const char *members)
{
	struct mm_alias *a;
	char buf[1024];
	char *tok;

	if (strlen(name) >= MM_MAX_NAME || strlen(members) >= sizeof(buf))
		return NULL;

	aliases->v = realloc(aliases->v, (aliases->n + 1) * sizeof(*aliases->v));
	a = &aliases->v[aliases->n];
	memset(a, 0, sizeof *a);
	strcpy(a->name, name);

	strcpy(buf, members);
	for (tok = strtok(buf, " \t"); tok; tok = strtok(NULL, " \t")) {
		int key = mm_key_intern(reg, tok, MM_KEY_REAL);
		if (key < 0)
			return NULL;
		mm_keyset_add(&a->keys, key);
		a->members[a->n_members++] = key;
	}

	aliases->n++;
	return a;
}
