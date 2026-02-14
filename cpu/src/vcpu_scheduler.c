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

#define CPU_SD_THR 5.0
#define CPU_MOVE_MIN 5.0
#define CPU_STICKY_EPS 5.0

typedef struct {
	char u[VIR_UUID_STRING_BUFLEN];
	int v, seen;
	unsigned long long prev;
} Prev;

typedef struct {
	virDomainPtr d;
	char u[VIR_UUID_STRING_BUFLEN];
	int v, cur, tgt;
	double util;
} Item;

static Prev *gP = NULL;
static int gPn = 0, gPc = 0;
static int gInit = 0;

static int pcpu_cnt(virConnectPtr c)
{
	virNodeInfo i;
	return (virNodeGetInfo(c, &i) == 0 && i.cpus > 0) ? (int)i.cpus : 1;
}

static void set_cpu(unsigned char *m, int ml, int c)
{
	memset(m, 0, ml);
	m[c / 8] |= (1 << (c % 8));
}

static int single_cpu(const unsigned char *m, int ml, int n)
{
	int f = -1;
	for (int c = 0; c < n; c++)
	{
		int b = c / 8, t = c % 8;
		if (b < ml && (m[b] & (1 << t)))
		{
			if (f != -1)
				return -1;
			f = c;
		}
	}
	return f;
}

static double sd(double *a, int n)
{
	double m = 0, v = 0;
	for (int i = 0; i < n; i++)
		m += a[i];
	m /= n;
	for (int i = 0; i < n; i++)
	{
		double d = a[i] - m;
		v += d * d;
	}
	return sqrt(v / n);
}

static int cmp_util(const void *A, const void *B)
{
	double a = ((Item *)A)->util, b = ((Item *)B)->util;
	return (a < b) ? 1 : (a > b) ? -1 : 0;
}

static Prev *prev_get(const char *u, int v)
{
	for (int i = 0; i < gPn; i++)
		if (gP[i].v == v && !strcmp(gP[i].u, u))
			return &gP[i];

	if (gPn == gPc)
	{
		gPc = gPc ? gPc * 2 : 64;
		gP = realloc(gP, gPc * sizeof(*gP));
	}

	Prev *e = &gP[gPn++];
	memset(e, 0, sizeof(*e));
	strncpy(e->u, u, sizeof(e->u) - 1);
	e->v = v;
	return e;
}

static int push(Item **a, int *n, int *c, Item x)
{
	if (*n == *c)
	{
		*c = *c ? *c * 2 : 64;
		*a = realloc(*a, (*c) * sizeof(**a));
		if (!*a)
			return 0;
	}
	(*a)[(*n)++] = x;
	return 1;
}

static void pin_one(Item *x, int ml)
{
	unsigned char m[ml];
	set_cpu(m, ml, x->tgt);
	virDomainPinVcpu(x->d, (unsigned)x->v, m, ml);
}

static void cpu_step(virConnectPtr c, int it)
{
	int p = pcpu_cnt(c), ml = VIR_CPU_MAPLEN(p), nd = 0;
	virDomainPtr *ds = NULL;

	nd = virConnectListAllDomains(c, &ds, VIR_CONNECT_LIST_DOMAINS_ACTIVE);
	if (nd <= 0)
	{
		free(ds);
		return;
	}

	Item *xs = NULL;
	int xn = 0, xc = 0;

	for (int i = 0; i < nd; i++)
	{
		virDomainInfo di;
		if (virDomainGetInfo(ds[i], &di))
			continue;

		int nv = (int)di.nrVirtCpu;
		if (nv <= 0)
			continue;

		char u[VIR_UUID_STRING_BUFLEN];
		if (virDomainGetUUIDString(ds[i], u))
			snprintf(u, sizeof(u), "NONUUID_%s",
					 virDomainGetName(ds[i]) ? virDomainGetName(ds[i]) : "x");

		virVcpuInfo vi[nv];
		unsigned char maps[nv * ml];
		if (virDomainGetVcpus(ds[i], vi, nv, maps, ml) < 0)
			continue;

		for (int v = 0; v < nv; v++)
		{
			Prev *pe = prev_get(u, v);
			unsigned long long cur = (unsigned long long)vi[v].cpuTime;
			unsigned long long dlt = (pe && pe->seen && cur >= pe->prev) ? (cur - pe->prev) : 0ULL;

			double util = (it > 0)
							  ? MIN(100.0, MAX(0.0, 100.0 * ((double)dlt / ((double)it * 1e9))))
							  : 0.0;

			if (pe)
			{
				pe->prev = cur;
				pe->seen = 1;
			}

			int curp = single_cpu(maps + v * ml, ml, p);
			if (curp < 0)
				curp = ((int)vi[v].cpu >= 0 && (int)vi[v].cpu < p) ? (int)vi[v].cpu : 0;

			Item x = {ds[i], {0}, v, curp, curp, util};
			strncpy(x.u, u, sizeof(x.u) - 1);

			if (!push(&xs, &xn, &xc, x))
				break;
		}
	}

	if (xn <= 0)
	{
		for (int i = 0; i < nd; i++)
			virDomainFree(ds[i]);
		free(ds);
		free(xs);
		return;
	}

	if (!gInit)
	{
		for (int i = 0; i < xn; i++)
		{
			xs[i].tgt = i % p;
			pin_one(&xs[i], ml);
		}
		gInit = 1;

		for (int i = 0; i < nd; i++)
			virDomainFree(ds[i]);
		free(ds);
		free(xs);
		return;
	}

	double curL[p];
	memset(curL, 0, sizeof(curL));
	for (int i = 0; i < xn; i++)
		curL[MAX(0, MIN(p - 1, xs[i].cur))] += xs[i].util;

	if (sd(curL, p) <= CPU_SD_THR)
	{
		for (int i = 0; i < nd; i++)
			virDomainFree(ds[i]);
		free(ds);
		free(xs);
		return;
	}

	qsort(xs, (size_t)xn, sizeof(*xs), cmp_util);

	double planL[p];
	memset(planL, 0, sizeof(planL));

	for (int i = 0; i < xn; i++)
	{
		int minp = 0;
		for (int j = 1; j < p; j++)
			if (planL[j] < planL[minp])
				minp = j;

		int curp = xs[i].cur, tgt = minp;
		if (curp >= 0 && curp < p && planL[curp] <= planL[minp] + CPU_STICKY_EPS)
			tgt = curp;

		xs[i].tgt = tgt;
		planL[tgt] += xs[i].util;
	}

	for (int i = 0; i < xn; i++)
		if (xs[i].tgt != xs[i].cur && xs[i].util >= CPU_MOVE_MIN)
			pin_one(&xs[i], ml);

	for (int i = 0; i < nd; i++)
		virDomainFree(ds[i]);
	free(ds);
	free(xs);
}



int is_exit = 0; // DO NOT MODIFY THIS VARIABLE

void CPUScheduler(virConnectPtr conn, int interval);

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

	// Get the total number of pCpus in the host
	signal(SIGINT, signal_callback_handler);

	while (!is_exit)
	// Run the CpuScheduler function that checks the CPU Usage and sets the pin at an interval of "interval" seconds
	{
		CPUScheduler(conn, interval);
		sleep(interval);
	}

	// Closing the connection
	virConnectClose(conn);
	return 0;
}


// /* COMPLETE THE IMPLEMENTATION */
void CPUScheduler(virConnectPtr conn, int interval)
{
	cpu_step(conn, interval);
}
