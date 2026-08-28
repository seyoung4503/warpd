/*
 * mm: mousemaster-parity engine for warpd.
 *
 * Key registry, key sets, and aliases shared by the combo engine.
 * Keys are interned ids; real keys, virtual keys, and alias members all
 * live in one namespace so combos and preconditions treat them alike.
 */

#ifndef MM_H
#define MM_H

#include <stdint.h>
#include <stdlib.h>

#define MM_MAX_KEYS 512
#define MM_KEYSET_WORDS (MM_MAX_KEYS / 64)
#define MM_MAX_NAME 32

struct mm_keyset {
	uint64_t bits[MM_KEYSET_WORDS];
};

static inline void mm_keyset_clear(struct mm_keyset *s)
{
	for (int i = 0; i < MM_KEYSET_WORDS; i++)
		s->bits[i] = 0;
}

static inline void mm_keyset_add(struct mm_keyset *s, int key)
{
	s->bits[key / 64] |= 1ULL << (key % 64);
}

static inline int mm_keyset_has(const struct mm_keyset *s, int key)
{
	return !!(s->bits[key / 64] & (1ULL << (key % 64)));
}

static inline int mm_keyset_empty(const struct mm_keyset *s)
{
	for (int i = 0; i < MM_KEYSET_WORDS; i++)
		if (s->bits[i])
			return 0;
	return 1;
}

static inline void mm_keyset_union(struct mm_keyset *dst, const struct mm_keyset *src)
{
	for (int i = 0; i < MM_KEYSET_WORDS; i++)
		dst->bits[i] |= src->bits[i];
}

enum mm_key_kind {
	MM_KEY_REAL,
	MM_KEY_VIRTUAL,
};

struct mm_keyreg {
	struct {
		char name[MM_MAX_NAME];
		enum mm_key_kind kind;
	} keys[MM_MAX_KEYS];
	size_t n;
};

struct mm_alias {
	char name[MM_MAX_NAME];
	struct mm_keyset keys;
	int members[MM_MAX_KEYS];
	size_t n_members;
};

struct mm_aliases {
	struct mm_alias *v;
	size_t n;
};

/* Returns the key id, interning the name if new. -1 when full. */
int mm_key_intern(struct mm_keyreg *reg, const char *name, enum mm_key_kind kind);
/* Returns the key id or -1 if the name is not a known key. */
int mm_key_lookup(const struct mm_keyreg *reg, const char *name);
const char *mm_key_name(const struct mm_keyreg *reg, int key);

struct mm_alias *mm_alias_lookup(const struct mm_aliases *aliases, const char *name);
/* Adds an alias whose members are interned as real keys. */
struct mm_alias *mm_alias_add(struct mm_aliases *aliases, struct mm_keyreg *reg,
			      const char *name, const char *members);

#endif
