/* Included by finder.c. Every file operation records how to reverse it.
 * Nested batches (New Folder with Selection) form one undo step. In a
 * copy job's child the steps go to the parent through a pipe. */
static int undo_depth, job_pipe = -1;
static void undo_start(const char *label)
{
	if (!undo_depth++) find_undo_begin(label);
}
static void undo_stop(void)
{
	if (undo_depth && !--undo_depth) find_undo_end();
}
static void record(int kind, const char *from, const char *to)
{
	if (job_pipe >= 0) {
		/* Names never contain newlines (find_name_ok). */
		dprintf(job_pipe, "U%d\n%s\n%s\n", kind, from ? from : "", to ? to : "");
		return;
	}
	find_undo_add(kind, from, to);
}
