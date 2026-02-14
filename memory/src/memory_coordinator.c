#include <stdio.h>
#include <stdlib.h>
#include <libvirt/libvirt.h>
#include <math.h>
#include <string.h>
#include <unistd.h>
#include <limits.h>
#include <signal.h>
#define MIN(a, b) ((a) < (b) ? a : b)
#define MAX(a, b) ((a) > (b) ? a : b)

#define KB 1024ULL
#define MB (1024ULL * KB)
#define VM_UNUSED_MIN_KB ((unsigned long)(100ULL * MB / KB))
#define VM_UNUSED_TGT_KB ((unsigned long)(200ULL * MB / KB))
#define HOST_FREE_MIN_KB ((unsigned long)(200ULL * MB / KB))
#define STEP_KB ((unsigned long)(50ULL * MB / KB))
#define MIN_VM_MEM_KB ((unsigned long)(256ULL * MB / KB))

typedef struct
{
	virDomainPtr d;
	unsigned long cur, max, unused;
} Vm;

static unsigned long unused_kb(virDomainMemoryStatStruct *s, int n)
{
	for (int i = 0; i < n; i++)
		if (s[i].tag == VIR_DOMAIN_MEMORY_STAT_UNUSED)
			return (unsigned long)s[i].val;
	return 0;
}

static int cmp_u_desc(const void *A, const void *B)
{
	unsigned long a = ((Vm *)A)->unused, b = ((Vm *)B)->unused;
	return (a < b) ? 1 : (a > b) ? -1 : 0;
}

static int cmp_u_asc(const void *A, const void *B)
{
	unsigned long a = ((Vm *)A)->unused, b = ((Vm *)B)->unused;
	return (a > b) ? 1 : (a < b) ? -1 : 0;
}

static void set_mem(Vm *v, unsigned long nkb, unsigned long *host)
{
	if (nkb == v->cur)
		return;
	virDomainSetMemory(v->d, nkb);
	*host += (v->cur > nkb) ? (v->cur - nkb) : 0;
	*host -= (nkb > v->cur) ? (nkb - v->cur) : 0;
	v->cur = nkb;
}

static void mem_step(virConnectPtr c, int it)
{
	unsigned long hf = (unsigned long)(virNodeGetFreeMemory(c) / KB);
	virDomainPtr *ds = NULL;
	int nd = virConnectListAllDomains(c, &ds, VIR_CONNECT_LIST_DOMAINS_ACTIVE);

	if (nd <= 0)
	{
		free(ds);
		return;
	}

	Vm *vs = calloc((size_t)nd, sizeof(*vs));
	int vn = 0;

	for (int i = 0; i < nd; i++)
	{
		virDomainInfo di;
		if (virDomainGetInfo(ds[i], &di))
			continue;

		virDomainSetMemoryStatsPeriod(ds[i], it, 0);

		virDomainMemoryStatStruct st[32];
		int g = virDomainMemoryStats(ds[i], st, 32, 0);

		vs[vn] = (Vm){ds[i],
					  (unsigned long)di.memory,
					  (unsigned long)virDomainGetMaxMemory(ds[i]),
					  (g > 0) ? unused_kb(st, g) : 0};

		if (!vs[vn].max)
			vs[vn].max = vs[vn].cur;
		vn++;
	}

	if (vn <= 0)
	{
		for (int i = 0; i < nd; i++)
			virDomainFree(ds[i]);
		free(ds);
		free(vs);
		return;
	}

	qsort(vs, (size_t)vn, sizeof(*vs), cmp_u_desc);

	for (int i = 0; i < vn; i++)
	{
		if (vs[i].unused <= VM_UNUSED_TGT_KB + STEP_KB)
			continue;

		unsigned long mr = (vs[i].unused > VM_UNUSED_MIN_KB) ? (vs[i].unused - VM_UNUSED_MIN_KB) : 0;
		unsigned long dec = MIN(STEP_KB, mr);

		unsigned long nkb = MAX(MIN_VM_MEM_KB, vs[i].cur > dec ? vs[i].cur - dec : vs[i].cur);
		nkb = MIN(nkb, vs[i].max);
		set_mem(&vs[i], nkb, &hf);
	}

	if (hf > HOST_FREE_MIN_KB)
	{
		qsort(vs, (size_t)vn, sizeof(*vs), cmp_u_asc);

		for (int i = 0; i < vn && hf > HOST_FREE_MIN_KB; i++)
		{
			if (!(vs[i].unused && vs[i].unused < VM_UNUSED_TGT_KB))
				continue;

			unsigned long give = MIN(STEP_KB, hf - HOST_FREE_MIN_KB);
			unsigned long nkb = MIN(vs[i].cur + give, vs[i].max);
			set_mem(&vs[i], nkb, &hf);
		}
	}

	for (int i = 0; i < nd; i++)
		virDomainFree(ds[i]);
	free(ds);
	free(vs);
}


int is_exit = 0; // DO NOT MODIFY THE VARIABLE

void MemoryScheduler(virConnectPtr conn, int interval);


/*
DO NOT CHANGE THE FOLLOWING FUNCTION
*/
void signal_callback_handler()
{
	printf("Caught Signal");
	is_exit = 1;
}

/*
DO NOT CHANGE THE FOLLOWING FUNCTION
*/
int main(int argc, char *argv[])
{
	virConnectPtr conn;

	if (argc != 2)
	{
		printf("Incorrect number of arguments\n");
		return 0;
	}

	// Gets the interval passes as a command line argument and sets it as the STATS_PERIOD for collection of balloon memory statistics of the domains
	int interval = atoi(argv[1]);

	conn = virConnectOpen("qemu:///system");
	if (conn == NULL)
	{
		fprintf(stderr, "Failed to open connection\n");
		return 1;
	}

	signal(SIGINT, signal_callback_handler);

	while (!is_exit)
	{
		// Calls the MemoryScheduler function after every 'interval' seconds
		MemoryScheduler(conn, interval);
		sleep(interval);
	}

	// Close the connection
	virConnectClose(conn);
	return 0;
}


// /*
// COMPLETE THE IMPLEMENTATION
// */

void MemoryScheduler(virConnectPtr conn, int interval)
{
	mem_step(conn, interval);
}
