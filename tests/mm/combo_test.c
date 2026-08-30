/*
 * Combo parser tests. Each case parses a combo property value and
 * compares the canonical dump against the expected rendering; inputs
 * come from mousemaster's docs/combo-reference.md examples.
 */

#include "../../src/mm/combo.h"

#include <stdio.h>
#include <string.h>

static struct mm_keyreg reg;
static struct mm_aliases aliases;
static struct mm_parse_ctx ctx = {&reg, &aliases, {0}};

static int failures;

static void expect(const char *input, const char *expected)
{
	struct mm_combolist list;
	char buf[2048] = {0};

	if (mm_parse_combolist(&ctx, input, &list) < 0) {
		printf("FAIL  %-50s parse error: %s\n", input, ctx.err);
		failures++;
		return;
	}

	for (size_t i = 0; i < list.n; i++) {
		char one[1024];
		mm_combo_dump(&ctx, &list.v[i], one, sizeof one);
		if (i)
			strcat(buf, " | ");
		strcat(buf, one);
	}

	if (strcmp(buf, expected)) {
		printf("FAIL  %s\n  expected: %s\n  actual:   %s\n", input,
		       expected, buf);
		failures++;
	} else {
		printf("ok    %s\n", input);
	}

	mm_combolist_free(&list);
}

static void expect_error(const char *input)
{
	struct mm_combolist list;

	if (mm_parse_combolist(&ctx, input, &list) == 0) {
		printf("FAIL  %-50s expected a parse error\n", input);
		mm_combolist_free(&list);
		failures++;
	} else {
		printf("ok    %s (rejected: %s)\n", input, ctx.err);
	}
}

int main(void)
{
	static const char *keys[] = {
	    "a", "b", "c", "d", "g", "i", "j", "k", "l", "s", "t", "x", "y",
	    "z", "f1", "tab", "enter", "esc", "space", "backspace", "capslock",
	    "leftshift", "leftctrl", "leftalt", "rightshift", "rightctrl",
	    "rightalt", "leftarrow", "uparrow", "rightarrow", "downarrow",
	};
	for (size_t i = 0; i < sizeof keys / sizeof *keys; i++)
		mm_key_intern(&reg, keys[i], MM_KEY_REAL);

	mm_key_intern(&reg, "iszoom", MM_KEY_VIRTUAL);

	mm_alias_add(&aliases, &reg, "modifierkey", "leftshift leftctrl leftalt");
	mm_alias_add(&aliases, &reg, "directionkey", "i k j l");
	mm_alias_add(&aliases, &reg, "oneshotkey", "leftshift leftctrl leftalt");

	/* Key moves and ordering */
	expect("+a +b", "+a +b");
	expect("+a -a +b -b", "+a -a +b -b");
	expect("#rightctrl", "#rightctrl");
	expect("a", "a");
	expect("{+a +b}", "{+a +b}");
	expect("+a {+b +c} -a", "+a {+b +c} -a");

	/* Durations */
	expect("+a-100 +b", "+a-100 +b");
	expect("+a-100-500 +b", "+a-100-500 +b");
	expect("+a-0-250 -a", "+a-0-250 -a");
	expect("{+a +b}-0-200", "{+a-0-200 +b-0-200}");
	expect("{+a +b wait-0-200}", "{+a-0-200 +b-0-200 wait-0-200}");

	/* Waits */
	expect("+a #{x} +b", "+a #{x} +b");
	expect("+a #{x y}-0-500 +b", "+a #{x y}-0-500 +b");
	expect("+a #{*}-0-500 +b", "+a #{*}-0-500 +b");
	expect("+a #{+}-0-500 +b", "+a #{+}-0-500 +b");
	expect("+a #{-}-0-500 +b", "+a #{-}-0-500 +b");
	expect("+a +{*}-0-500 +b", "+a +{*}-0-500 +b");
	expect("+a wait-100 +b", "+a wait-100 +b");
	expect("#!{leftshift}-200 +leftshift", "#!{leftshift}-200 +leftshift");
	expect("{-a -b #{*}}", "{-a -b #{*}}");

	/* Aliases */
	expect("+modifierkey", "+modifierkey");
	expect("-directionkey", "-directionkey");
	expect("*directionkey", "i k j l");
	expect("+*directionkey", "+i +k +j +l");
	expect("{+*modifierkey}", "{+leftshift +leftctrl +leftalt}");
	expect("{*directionkey?}", "{i? k? j? l?}");
	expect("{*oneshotkey+}", "{leftshift? leftctrl? leftalt?}+");
	expect("#{modifierkey}", "#{leftshift leftctrl leftalt}");

	/* Negation and optionality */
	expect("+!modifierkey +a", "+!modifierkey +a");
	expect("{+a #b?}", "{+a #b?}");
	expect("+capslock #!capslock? -capslock",
	       "+capslock #!capslock? -capslock");

	/* Preconditions */
	expect("^{rightalt} +uparrow", "^{rightalt} +uparrow");
	expect("_{leftctrl} +a", "_{[leftctrl]} +a");
	expect("_{leftctrl leftshift} +a", "_{[leftctrl] [leftshift]} +a");
	expect("_{none} +a", "_{none} +a");
	expect("_{none | modifierkey} +a",
	       "_{none | [leftshift leftctrl leftalt]} +a");
	expect("_{leftshift*leftctrl} +a", "_{[leftshift leftctrl]} +a");
	expect("^{rightalt} _{none | modifierkey} +uparrow",
	       "^{rightalt} _{none | [leftshift leftctrl leftalt]} +uparrow");
	expect("_{iszoom} +a", "_{[iszoom]} +a");

	/* App preconditions */
	expect("^{rustdesk.exe} +space", "^{rustdesk.exe} +space");
	expect("_{firefox.exe | chrome.exe} +a",
	       "_{app:firefox.exe} _{app:chrome.exe} +a");

	/* Multi-combo */
	expect("+esc | -a | +leftalt +b", "+esc | -a | +leftalt +b");

	/* Spec recipes */
	expect("#!{f1}-200 +f1 -f1-0-200 +f1 -f1-200",
	       "#!{f1}-200 +f1 -f1-0-200 +f1 -f1-200");
	expect("+capslock #!{capslock}-200", "+capslock #!{capslock}-200");
	expect("{+g +i}-0-500 #{-}-0-1000 +c -c +b",
	       "{+g-0-500 +i-0-500} #{-}-0-1000 +c -c +b");
	expect("#!{oneshotkey}-200 {*oneshotkey+} #!{a oneshotkey}-0-2000 +a",
	       "#!{leftshift leftctrl leftalt}-200 {leftshift? leftctrl? leftalt?}+ #!{a leftshift leftctrl leftalt}-0-2000 +a");

	/* Errors */
	expect_error("+notakey");
	expect_error("");
	expect_error("+!*modifierkey");

	printf("\n%s (%d failure%s)\n", failures ? "FAILED" : "PASSED",
	       failures, failures == 1 ? "" : "s");
	return failures ? 1 : 0;
}
