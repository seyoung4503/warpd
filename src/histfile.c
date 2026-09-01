#include "warpd.h"

static struct {
	int sz;
	struct histfile_ent ents[MAX_HIST_ENTS];
} hist;

static void read_hist(const char *path)
{
	hist.sz = 0;

	int fd = open(path, O_RDWR|O_CREAT, 0600);
	if (fd < 0) {
		/* Can't open the history file (e.g. data dir missing): run
		 * without persisted history rather than killing the daemon. */
		perror("warpd: history open");
		return;
	}

	read(fd, &hist, sizeof(hist));
	close(fd);

	/* sz comes straight from the file; a corrupt or crafted value would
	 * drive out-of-bounds reads/writes on the fixed ents[] array. */
	if (hist.sz < 0 || hist.sz > MAX_HIST_ENTS)
		hist.sz = 0;
}

size_t histfile_read(struct histfile_ent **entries)
{
	read_hist(get_data_path("history"));

	*entries = hist.ents;
	return hist.sz;
}

void histfile_add(int x, int y)
{
	int i, n;
	const char *histpath = get_data_path("history");

	read_hist(histpath);

	n = 0;
	for (i = 0; i < hist.sz; i++)
		if (!((abs(hist.ents[i].x - x) < 30) && 
			(abs(hist.ents[i].y - y) < 30)))
			hist.ents[n++] = hist.ents[i];

	if (n == MAX_HIST_ENTS) {
		memmove(hist.ents, hist.ents+1, sizeof(hist.ents[0])*(MAX_HIST_ENTS-1));
		n--;
	}

	hist.ents[n].x = x;
	hist.ents[n].y = y;
	hist.sz = n+1;

	int fd = open(histpath, O_RDWR|O_CREAT, 0600);
	if (fd < 0) {
		/* Can't persist history: skip silently rather than dying on
		 * a mouse click. */
		perror("warpd: history write");
		return;
	}

	write(fd, &hist, sizeof(hist));
	close(fd);
}
