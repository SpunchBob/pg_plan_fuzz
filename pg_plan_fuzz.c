#include "c.h"
#include "catalog/pg_type_d.h"
#include "postgres.h"

#include "catalog/catalog.h"
#include <stdbool.h>
#include <string.h>
#include <math.h>

#include "nodes/nodes.h"
#include "nodes/pathnodes.h"
#include "access/genam.h"
#include "access/heapam.h"
#include "access/relation.h"
#include "catalog/namespace.h"
#include "catalog/pg_collation.h"
#include "catalog/pg_index.h"
#include "catalog/pg_proc.h"
#include "commands/prepare.h"
#include "commands/proclang.h"
#include "mb/pg_wchar.h"
#include "miscadmin.h"
#include "nodes/nodeFuncs.h"
#include "nodes/params.h"
#include "optimizer/appendinfo.h"
#include "optimizer/clauses.h"
#include "optimizer/cost.h"
#include "optimizer/geqo.h"
#include "optimizer/joininfo.h"
#include "optimizer/optimizer.h"
#include "optimizer/pathnode.h"
#include "optimizer/paths.h"
#include "optimizer/plancat.h"
#include "optimizer/planner.h"
#include "optimizer/prep.h"
#include "optimizer/restrictinfo.h"
#include "parser/analyze.h"
#include "parser/parsetree.h"
#include "parser/scansup.h"
#include "partitioning/partbounds.h"
#include "storage/lockdefs.h"
#include "tcop/utility.h"
#include "utils/backend_status.h"
#include "utils/builtins.h"
#include "utils/float.h"
#include "utils/guc.h"
#include "utils/lsyscache.h"
#include "utils/memutils.h"
#include "utils/palloc.h"
#include "utils/rel.h"
#include "utils/snapmgr.h"
#include "utils/syscache.h"
#include "utils/elog.h"

#include "catalog/pg_class.h"

#include "executor/spi.h"
#include "catalog/pg_type.h"

#include "plpgsql.h"
#include "fmgr.h"

#include "executor/spi.h"

#define NO                      100.00
#define YES                     0.0001

static const int    MAX_JOIN_RECOURSE_LEVEL = 1000000;

typedef struct {
    bool is_need;
    List *atts;
    Oid relid;
} IndexesToGenerate;

PG_MODULE_MAGIC;
void _PG_init (void);

bool current_enable_hashjoin        = true;
bool current_enable_mergejoin       = true;
bool current_enable_nestloop        = true;
bool current_enable_seqscan         = true;
bool current_enable_indexscan       = true;
bool current_enable_indexonlyscan   = true;

bool dump_choices                   = false;

char* vector                        = NULL;
int  point_pos                      = 1;

// -----------------------------------------------------------------------------
//                                      STRUCTS
// -----------------------------------------------------------------------------

static bool*        is_select;
static bool*        join_link;
static int          join_recourse_level_    = 0;
static int          scan_recourse_level_    = 1;
static List*        current_join_pathlist   = NIL;
static List*        current_scan_pathlist   = NIL;
static List*        list_of_joinrelids      = NIL;
static Relids       current_joinrelids      = NULL;

// -----------------------------------------------------------------------------
//                                         GUC
// -----------------------------------------------------------------------------

static bool     force_hashjoin      = false;
static bool     force_mergejoin     = false;
static bool     force_nestloop      = false;
static bool     force_seqscan       = false;
static bool     force_indexscan     = false;
static bool     force_indexonlyscan = false;
static bool     force_bitmapscan    = false;
static int      join_recourse_level = 0;
static int      scan_recourse_level = 0;
static bool     logging_mode        = false;

// -----------------------------------------------------------------------------
//                                   HOOKS - VARS
// -----------------------------------------------------------------------------

static join_search_hook_type            prev_join_search = NULL;
static post_parse_analyze_hook_type     prev_post_parse_analyzer_hook = NULL;
static planner_hook_type                prev_planner = NULL;
static set_rel_pathlist_hook_type       prev_set_rel_pathlist = NULL;
static get_relation_info_hook_type      prev_get_relation_info_hook = NULL;
static ExecutorEnd_hook_type            prev_ExecutorEnd = NULL;

// -----------------------------------------------------------------------------
//                          EXT. PROCEDURES - DECLARATIONS
// -----------------------------------------------------------------------------

static int          pg_plan_fuzz_set_config_option(
                    const char* value,
                    const char* name
                    );
static const char*  pg_plan_fuzz_node_type_to_str    (int type);

static void         pg_plan_fuzz_join_operator       (int type);
static void         pg_plan_fuzz_join_transformator  ();
static void         pg_plan_fuzz_join_coster         (int node_type);
static void         pg_plan_fuzz_join_set_relids     (Relids bms1, Relids bms2);
static void         pg_plan_fuzz_join_add_relids     ();

static void         pg_plan_fuzz_scan_operator       (int type);
static void         pg_plan_fuzz_scan_coster         (int node_type);

static void         pg_plan_fuzz_clear               ();
static void         pg_plan_fuzz_clear_join_enables  ();
static void         pg_plan_fuzz_clear_scan_enables  ();
static void         pg_plan_fuzz_init                ();

static void         pg_plan_fuzz_force_mergejoin     ();
static void         pg_plan_fuzz_force_hashjoin      ();
static void         pg_plan_fuzz_force_nestloop      ();

static void         pg_plan_fuzz_force_seqscan       ();
static void         pg_plan_fuzz_force_indexscan     ();
static void         pg_plan_fuzz_force_indexonlyscan ();
static void         pg_plan_fuzz_force_bitmapscan    ();

static void         pg_plan_fuzz_scan_dump_choices   (RelOptInfo *rel,
                                                      RangeTblEntry *rte);
static void         pg_plan_fuzz_join_dump_choices   (RelOptInfo *rel,
                                                      PlannerInfo* root);

static void         pg_plan_fuzz_vec_exception_handler(char* vector);
static bool         pg_plan_fuzz_is_vector_active();
static char*        pg_plan_fuzz_slice(int slice_id);

static int          pg_plan_fuzz_hex_to_dec_char(char c);
static int          pg_plan_fuzz_hex_to_dec_string(char* str);
static int          pg_plan_fuzz_get_scan_type_by_val(int val);
static int          pg_plan_fuzz_get_join_type_by_val(int val);

static IndexesToGenerate* 
pg_plan_fuzz_index_system_analyzer(Query *query);

static List*        pg_plan_fuzz_index_system_get_fields(Oid relid);
static void         pg_plan_fuzz_index_system_generate_indexes(Oid relid, List* fields);

// In this function we will check out our current tables,
// that acting in query. 

static IndexesToGenerate*
pg_plan_fuzz_index_system_analyzer(Query *query)
{
    Relation        relation;
    bool            result;
    ListCell        *lc_rte; 
    ListCell        *lc_index;
	int             cursor;
    int             indexes_count;
    TupleDesc       rd_att;
    List            *rd_indexlist;
    RangeTblEntry   *rte;
    char            *attr_name;
    AttrDefault     *attr_def;
    IndexesToGenerate *itg;

    itg = (IndexesToGenerate*)palloc0(sizeof(IndexesToGenerate));

    itg->is_need = false;
    itg->atts = NIL;
    itg->relid = 0; 

    foreach(lc_rte, query->rtable)
    {
        rte = (RangeTblEntry*)lfirst(lc_rte);

        if (rte->relid == 0) continue;
    
        relation = relation_open(rte->relid, NoLock);
        rd_att = RelationGetDescr(relation);
        rd_indexlist = RelationGetIndexList(relation);

        foreach (lc_index, rd_indexlist) 
        {
            Oid val = lfirst_oid(lc_index);
        }

        cursor = 0;

        while (cursor < rd_att->natts) 
        {
            elog(INFO, "Attr name: %s", rd_att->attrs[cursor].attname.data);
            cursor++;
        }
        relation_close(relation, NoLock);
    }

	return itg;
}

static List*         pg_plan_fuzz_index_system_get_fields(Oid relid)
{
    char* relname;
    char* query;
    char* query_result;
    List* result;
    ListCell* lc;
    SPITupleTable *tuptable;
    uint64 nrows;
    Datum cstrdatum;
    Oid argtype;
    HeapTuple htup;
    int rc;
    MemoryContext caller_context;

    query = "select column_name, data_type from information_schema.columns where table_name = $1::text";
    relname = get_rel_name(relid);
    cstrdatum = CStringGetTextDatum(relname);
    argtype = TEXTOID;
    result = NIL;
    caller_context = CurrentMemoryContext;
    query_result = NULL;

    SPI_connect();

    // Is this really gonna work?

    rc = SPI_execute_with_args(
        query,
        1,
        &argtype,
        &cstrdatum,
        NULL,
        true,
        0);

    tuptable = SPI_tuptable;
    nrows = SPI_processed;

    if (rc == SPI_OK_SELECT && nrows > 0 && tuptable != NULL)
    {
        htup = tuptable->vals[0];
        char* spi_result = SPI_getvalue(htup, tuptable->tupdesc, 3);
        if (spi_result != NULL)
        {
            MemoryContext old_context = MemoryContextSwitchTo(caller_context);
            query_result = pstrdup(spi_result);
            MemoryContextSwitchTo(old_context);
        }
    }

    SPI_finish();

    elog(INFO, "%s", query_result);

    return result;
}

// -----------------------------------------------------------------------------
//                          CORE STUFF - DECLARATIONS
// -----------------------------------------------------------------------------

static void         create_plain_partial_paths       (
                    PlannerInfo *root,
                    RelOptInfo *rel
                    );
static bool         has_join_restriction             (
                    PlannerInfo *root,
                    RelOptInfo *rel
                    );
static void         make_rels_by_clause_joins        (
                    PlannerInfo *root,
                    RelOptInfo *old_rel,
                    List *other_rels,
                    int first_rel_idx
                    );
static void         make_rels_by_clauseless_joins    (
                    PlannerInfo *root,
                    RelOptInfo *old_rel,
                    List *other_rels
                    );
static void         free_child_join_sjinfo           (SpecialJoinInfo *sjinfo);
static void         populate_joinrel_with_paths      (
                    PlannerInfo *root,
                    RelOptInfo *rel1,
                    RelOptInfo *rel2,
                    RelOptInfo *joinrel,
                    SpecialJoinInfo *sjinfo,
                    List *restrictlist
        );

static void         add_paths_to_joinrel_wrapper    (
                    PlannerInfo *root,
                    RelOptInfo *joinrel,
                    RelOptInfo *outerrel,
                    RelOptInfo *innerrel,
                    JoinType jointype,
                    SpecialJoinInfo *sjinfo,
                    List *restrictlist
                    );

static void         set_plain_rel_pathlist(
                    PlannerInfo *root,
                    RelOptInfo *rel,
                    RangeTblEntry *rte
                    );

static RelOptInfo   *pg_plan_fuzz_make_join_rel     (
                    PlannerInfo *root,
                    RelOptInfo *rel1,
                    RelOptInfo *rel2
                    );

// -----------------------------------------------------------------------------
//                          EXT. PROCEDURES - IMPLEMENTATIONS
// -----------------------------------------------------------------------------
//

static int          pg_plan_fuzz_get_scan_type_by_val(int val)
{
    if (val > 0 &&  val <= 16383)    return T_SeqScan;
    else if (val > 16383 && val <= 32766)    return T_IndexScan;
    else if (val > 32766 && val <= 49149)    return T_IndexOnlyScan;
    else if (val > 49149)                    return T_BitmapHeapScan;
    return 0;
}


static int          pg_plan_fuzz_get_join_type_by_val(int val)
{
    if (val > 0 && val <= 21845)       return T_HashJoin;
    if (val > 21845 && val <= 43690)    return T_MergeJoin;
    if (val > 43690)                    return T_NestLoop;
    return 0;
}

static int          pg_plan_fuzz_hex_to_dec_char(char c)
{
    switch (c)
    {
        case '0': return 0;
        case '1': return 1;
        case '2': return 2;
        case '3': return 3;
        case '4': return 4;
        case '5': return 5;
        case '6': return 6;
        case '7': return 7;
        case '8': return 8;
        case '9': return 9;
        case 'a': return 10;
        case 'b': return 11;
        case 'c': return 12;
        case 'd': return 13;
        case 'e': return 14;
        case 'f': return 15;
        default : return 0;
    } return 0;
}

static int          pg_plan_fuzz_hex_to_dec_string(char* str)
{
    int size;
    int result;
    int power;

    result = 0;
    size = 4;
    power = size - 1;

    for (int idx = 0; idx < size - 1; idx++)
    {
       result += pg_plan_fuzz_hex_to_dec_char(str[idx]) * pow(16, power);
       power--;
    }

    return result;
}

static char*     pg_plan_fuzz_slice(int slice_id)
{
    char * slice;
    int step;
    int start;
    int end;
    int slice_cur;

    slice_cur = 0;

    slice   = (char*)palloc0(5);

    step    = 4;
    start   = step * slice_id;
    end     = start + step;

    if (!(start + step <= strlen(vector)))
    {
        return "";
    }

    for (int idx = start; idx < end; idx++)
    {
        slice[slice_cur] = vector[idx];
        slice_cur++;
    }

    return slice;
}

static bool         pg_plan_fuzz_is_vector_active()
{
    int idx;
    idx = 0;
    while (vector[idx] != '\0')
    {
        if (vector[idx] != '0')
            return true;
        idx++;
    }
    return false;
}

static void         pg_plan_fuzz_vec_exception_handler(char* vector)
{

/*----------
 * New-style error reporting API: to be used in this way:
 *		ereport(ERROR,
 *				errcode(ERRCODE_UNDEFINED_CURSOR),
 *				errmsg("portal \"%s\" not found", stmt->portalname),
 *				... other errxxx() fields as needed ...);
 */

    int idx;
    int vec_len;
    idx = 0;
    vec_len = strlen(vector);

    if (vec_len % 4 != 0)
        ereport(ERROR,
                errmsg("Vector format error: Length %d is not multiple of 4", vec_len));

    while (vector[idx] != '\0')
    {
        bool result = ((int)vector[idx] >= 48 && (int)vector[idx] <= 57) ||
                      ((int)vector[idx] >= 65 && (int)vector[idx] <= 70) ||
                      ((int)vector[idx] >= 97 && (int)vector[idx] <= 102);
       if (!result)
           ereport(ERROR,
           errmsg("Vector format error: Incorrect not HEX value at position: %d"
               , idx));
       idx++;
    }
}

static void         pg_plan_fuzz_join_dump_choices   (RelOptInfo *rel,
                                                      PlannerInfo* root)
{

    if (dump_choices)
    {
        int             parametred;
        int             not_parametred;
        int             id;
        int             x;
        int             smallest_id;
        ListCell        *lc;
        Path            *path;
        Path            *smallest_path;
        RangeTblEntry   *rte;

        smallest_id     = 0;
        x               = -1;
        parametred      = 0;
        not_parametred  = 0;
        id              = 0;
        smallest_path = (Path*)list_nth(rel->pathlist, 0);

        foreach (lc, rel->pathlist)
        {
            path = (Path*)lfirst(lc);
            if (path->param_info == NULL) not_parametred += 1;
            else                          parametred     += 1;
        }

        elog(INFO, "|===========\tSTANDARD_JOIN_SEARCH POINT\t===========|");
        elog(INFO, "");
        elog(INFO,
            "\tcurrent point position:\t\t%d",
            point_pos);

        elog(INFO,
            "\tGROUP:\t\t\t");

        // See PG17 bitmapset.c : /src/backend/nodes/bitmapset.c

        while ((x = bms_next_member(rel->relids, x)) >= 0)
        {
            rte = root->simple_rte_array[x];
            elog(INFO, "\t\t\trel:\t%s", get_rel_name(rte->relid));
        }

        elog(INFO,
             "\tcount of parametred:\t\t%d",
             parametred
             );

        elog(INFO,
             "\tcount of not paramtered:\t%d",
             not_parametred);


        elog(INFO, "");
        elog(INFO, "\tPATH DATA FROM PATHLIST\t\t");
        elog(INFO, "");

        foreach (lc, rel->pathlist)
        {
            path = (Path*)lfirst(lc);

            elog(INFO, "\t\tid:\t\t\t%d", id);
            elog(INFO, "\t\tpathtype:\t\t%s",
                    pg_plan_fuzz_node_type_to_str(path->pathtype));
            elog(INFO, "\t\tstartup_cost:\t\t%f", path->startup_cost);
            elog(INFO, "\t\ttotal_cost:\t\t%f", path->total_cost);
            elog(INFO, "\t\tis_sorted:\t\t%s",
                    path->pathkeys != NIL ? "Yes" : "No");
            elog(INFO, "\t\tis_parametered:\t\t%s",
                    path->param_info == NULL ? "No" : "Yes");

            id++;
            if (smallest_path->total_cost > path->total_cost)
            {
                smallest_path = path;
                smallest_id   = id;
            }

            elog(INFO, "\n");
        }

        elog(INFO, "\tSMALLEST PATH\t\t");

        elog(INFO, "");

        elog(INFO, "\t\tsmallest_id:\t\t%d", smallest_id);

        elog(INFO, "\t\tpathtype:\t\t%s",
                pg_plan_fuzz_node_type_to_str(smallest_path->pathtype));

        elog(INFO, "\t\ttotal_cost:\t\t%f", smallest_path->total_cost);

        elog(INFO, "");
        elog(INFO, "|===========================================================|\n\n");
    }
}

static void         pg_plan_fuzz_scan_dump_choices   (RelOptInfo *rel, RangeTblEntry *rte)
{
    if (dump_choices)
    {
        int         parametred;
        int         not_parametred;
        int         id;
        int         smallest_id;
        ListCell    *lc;
        Path        *path;
        Path        *smallest_path;

        smallest_id     = 0;
        parametred      = 0;
        not_parametred  = 0;
        id              = 0;

        smallest_path = (Path*)list_nth(rel->pathlist, 0);

        foreach (lc, rel->pathlist)
        {
            path = (Path*)lfirst(lc);
            if (path->param_info == NULL) not_parametred += 1;
            else                          parametred     += 1;
        }

        elog(INFO, "|===========\tSET_REL_PATHLIST_HOOK POINT\t===========|");
        elog(INFO, "");

        elog(INFO,
            "\tcurrent point position:\t\t%d",
            point_pos);

        // See PG17 lsyscache.c : /src/backend/utils/cache/lsyscache.c

        elog(INFO,
            "\tcurrent table:\t\t\t%s",
            get_rel_name(rte->relid));

        elog(INFO,
             "\tcount of parametred:\t\t%d",
             parametred
             );

        elog(INFO,
             "\tcount of not paramtered:\t%d",
             not_parametred);

        elog(INFO, "");
        elog(INFO, "\tPATH DATA FROM PATHLIST\t\t");
        elog(INFO, "");

        foreach (lc, rel->pathlist)
        {
            path = (Path*)lfirst(lc);

            elog(INFO, "\t\tid:\t\t\t%d", id);
            elog(INFO, "\t\tpathtype:\t\t%s",
                    pg_plan_fuzz_node_type_to_str(path->pathtype));
            elog(INFO, "\t\tstartup_cost:\t\t%f", path->startup_cost);
            elog(INFO, "\t\ttotal_cost:\t\t%f", path->total_cost);
            elog(INFO, "\t\tis_sorted:\t\t%s",
                    path->pathkeys != NIL ? "Yes" : "No");
            elog(INFO, "\t\tis_parametered:\t\t%s",
                    path->param_info == NULL ? "No" : "Yes");
            elog(INFO, "\n");

            id++;

            if (smallest_path->total_cost > path->total_cost)
            {
                smallest_path = path;
                smallest_id = id;
            }
        }

        elog(INFO, "\tSMALLEST PATH\t\t");

        elog(INFO, "");

        elog(INFO, "\t\tsmallest_id:\t\t%d", smallest_id);

        elog(INFO, "\t\tpathtype:\t\t%s",
                pg_plan_fuzz_node_type_to_str(smallest_path->pathtype));

        elog(INFO, "\t\ttotal_cost:\t\t%f", smallest_path->total_cost);

        elog(INFO, "");

        elog(INFO, "|===========================================================|\n\n");
    }
}

static void         pg_plan_fuzz_clear_scan_enables  ()
{
    pg_plan_fuzz_set_config_option("enable_seqscan",
        current_enable_seqscan ? "on" : "off");
    pg_plan_fuzz_set_config_option("enable_indexscan",
        current_enable_indexscan ? "on" : "off");
    pg_plan_fuzz_set_config_option("enable_indexonlyscan",
        current_enable_indexonlyscan ? "on" : "off");
    pg_plan_fuzz_set_config_option("enable_bitmapscan", "on");
}

static void         pg_plan_fuzz_scan_operator       (int type)
{
    if (type != 0)
    {
        switch ( type )
        {
            case T_SeqScan:         { pg_plan_fuzz_force_seqscan(); break; }
            case T_IndexScan:       { pg_plan_fuzz_force_indexscan(); break; }
            case T_IndexOnlyScan:   { pg_plan_fuzz_force_indexonlyscan(); break; }
            case T_BitmapHeapScan: { pg_plan_fuzz_force_bitmapscan(); break; }
            default: break;
        }
   }
    else
    {
        if (force_seqscan)          pg_plan_fuzz_force_seqscan();
        if (force_indexscan)        pg_plan_fuzz_force_indexscan();
        if (force_indexonlyscan)    pg_plan_fuzz_force_indexonlyscan();
        if (force_bitmapscan)       pg_plan_fuzz_force_bitmapscan();
    }
}

static void         pg_plan_fuzz_scan_coster         (int node_type)
{
    ListCell    *lc;
    Path        *path;
    NodeTag     type;
    bool        is_vector_active;

    type = 0;
    is_vector_active = pg_plan_fuzz_is_vector_active();

    if (node_type != 0) { type = node_type; }
    else
    {
        if (force_seqscan)          type = T_SeqScan;
        if (force_indexscan)        type = T_IndexScan;
        if (force_indexonlyscan)    type = T_IndexOnlyScan;
        if (force_bitmapscan)       type = T_BitmapHeapScan;

        if (!type) return;
    }

    foreach (lc, current_scan_pathlist)
    {
        path = (Path*)lfirst(lc);

        if (is_vector_active)
        {
            if (path->pathtype == type) path->total_cost = YES;
            else                        path->total_cost = NO;
        }
        else if (scan_recourse_level_ == scan_recourse_level)
        {
            if (path->pathtype == type) path->total_cost = YES;
            else                        path->total_cost = NO;
        }
    }

}

static void         pg_plan_fuzz_force_seqscan       ()
{
    pg_plan_fuzz_set_config_option("enable_seqscan", "on");
    pg_plan_fuzz_set_config_option("enable_indexscan", "off");
    pg_plan_fuzz_set_config_option("enable_indexonlyscan", "off");
    pg_plan_fuzz_set_config_option("enable_bitmapscan", "off");

    enable_seqscan          = true;
    enable_indexscan        = false;
    enable_indexonlyscan    = false;
    enable_bitmapscan       = false;
}

static void         pg_plan_fuzz_force_indexscan     ()
{
    pg_plan_fuzz_set_config_option("enable_seqscan", "off");
    pg_plan_fuzz_set_config_option("enable_indexscan", "on");
    pg_plan_fuzz_set_config_option("enable_indexonlyscan", "off");
    pg_plan_fuzz_set_config_option("enable_bitmapscan", "off");

    enable_seqscan          = false;
    enable_indexscan        = true;
    enable_indexonlyscan    = false;
    enable_bitmapscan       = false;
}

static void         pg_plan_fuzz_force_indexonlyscan ()
{
    pg_plan_fuzz_set_config_option("enable_seqscan", "off");
    pg_plan_fuzz_set_config_option("enable_indexscan", "off");
    pg_plan_fuzz_set_config_option("enable_indexonlyscan", "on");
    pg_plan_fuzz_set_config_option("enable_bitmapscan", "off");

    enable_seqscan          = false;
    enable_indexscan        = false;
    enable_indexonlyscan    = true;
    enable_bitmapscan       = false;
}

static void         pg_plan_fuzz_force_bitmapscan    ()
{
    pg_plan_fuzz_set_config_option("enable_seqscan", "off");
    pg_plan_fuzz_set_config_option("enable_indexscan", "off");
    pg_plan_fuzz_set_config_option("enable_indexonlyscan", "off");
    pg_plan_fuzz_set_config_option("enable_bitmapscan", "on");

    enable_seqscan          = false;
    enable_indexscan        = false;
    enable_indexonlyscan    = false;
    enable_bitmapscan       = true;
}

static void pg_plan_fuzz_join_add_relids()
{
    list_of_joinrelids = lappend(
        list_of_joinrelids,
        current_joinrelids);
}

static void pg_plan_fuzz_join_set_relids(Relids bms1, Relids bms2)
{
    Relids joinrelids;
    joinrelids = bms_union(bms1, bms2);

    if (current_joinrelids == NULL)
        current_joinrelids = joinrelids;

    if (!bms_equal(current_joinrelids, joinrelids))
    {
        if (logging_mode)
        {
            elog(INFO, "---------------------------- RELATION -----------------------------");
        }
        pg_plan_fuzz_join_add_relids();
        if (force_hashjoin || force_mergejoin || force_nestloop)
            pg_plan_fuzz_clear_join_enables();
        current_joinrelids = joinrelids;
        join_recourse_level_++;
    }
}

static void pg_plan_fuzz_join_coster(int node_type)
{
    ListCell    *lc;
    Path        *path;
    int         type;
    bool        is_vector_active;

    type = 0;
    is_vector_active = pg_plan_fuzz_is_vector_active();

    if (node_type != 0) { type = node_type; }
    else
    {
        if (force_hashjoin)     type = T_HashJoin;
        if (force_mergejoin)    type = T_MergeJoin;
        if (force_nestloop)     type = T_NestLoop;
        if (type == 0)              return;
    }

    foreach (lc, current_join_pathlist)
    {
        path = (Path*)lfirst(lc);

        if (is_vector_active)
        {
            if (path->pathtype == type) path->total_cost = YES;
            else                        path->total_cost = NO;
        }
        else if (join_recourse_level_ == join_recourse_level)
        {
            if (path->pathtype == type) path->total_cost    = YES;
            else                        path->total_cost    = NO;
        }
    }
}

static void pg_plan_fuzz_join_transformator ()
{
    if (join_recourse_level_ == join_recourse_level)
    {
        pg_plan_fuzz_join_operator(0);
    }
}

static void pg_plan_fuzz_force_mergejoin ()
{
    pg_plan_fuzz_set_config_option("enable_mergejoin", "on");
    pg_plan_fuzz_set_config_option("enable_hashjoin", "off");
    pg_plan_fuzz_set_config_option("enable_nestloop", "off");

    enable_mergejoin    = true;
    enable_hashjoin     = false;
    enable_nestloop     = false;
}

static void pg_plan_fuzz_force_hashjoin ()
{
    pg_plan_fuzz_set_config_option("enable_mergejoin", "off");
    pg_plan_fuzz_set_config_option("enable_hashjoin", "on");
    pg_plan_fuzz_set_config_option("enable_nestloop", "off");

    enable_mergejoin    = false;
    enable_hashjoin     = true;
    enable_nestloop     = false;
}

static void pg_plan_fuzz_force_nestloop ()
{
    pg_plan_fuzz_set_config_option("enable_mergejoin", "off");
    pg_plan_fuzz_set_config_option("enable_hashjoin", "off");
    pg_plan_fuzz_set_config_option("enable_nestloop", "on");

    enable_mergejoin    = false;
    enable_hashjoin     = false;
    enable_nestloop     = true;
}

// Actually we need to revert state of GUC's
// But i do not thnik that is needed in our case
// It is not nessecary for fuzzer

static void pg_plan_fuzz_clear_join_enables ()
{

    pg_plan_fuzz_set_config_option("enable_hashjoin",
         current_enable_hashjoin ? "on" : "off");
    pg_plan_fuzz_set_config_option("enable_mergejoin",
        current_enable_mergejoin ? "on" : "off");
    pg_plan_fuzz_set_config_option("enable_nestloop",
        current_enable_nestloop ? "on" : "off");
}

static void pg_plan_fuzz_join_operator (int type)
{
    if (type != 0)
    {
        switch (type)
        {
            case T_HashJoin:    { pg_plan_fuzz_force_hashjoin(); break;  }
            case T_MergeJoin:   { pg_plan_fuzz_force_mergejoin(); break; }
            case T_NestLoop:  { pg_plan_fuzz_force_nestloop(); break; }
            default: break;
        }
    }
    else
    {
        if (force_hashjoin)     pg_plan_fuzz_force_hashjoin();
        if (force_mergejoin)    pg_plan_fuzz_force_mergejoin();
        if (force_nestloop)     pg_plan_fuzz_force_nestloop();
    }
}

static void pg_plan_fuzz_init ()
{
    MemoryContext ccxt;
    ccxt        = CurrentMemoryContext;

    MemoryContextSwitchTo(TopMemoryContext);

    join_link   = (bool*)palloc0(sizeof(bool));
    *join_link  =  false;
    is_select   = (bool*)palloc0(sizeof(bool));
    *is_select  =  true;

    MemoryContextSwitchTo(ccxt);
}

static void pg_plan_fuzz_clear()
{
    join_recourse_level_    = 0;
    scan_recourse_level_    = 1;
    current_joinrelids      = NULL;
    list_of_joinrelids      = NIL;
    point_pos               = 1;
    *join_link              = false;
    pg_plan_fuzz_clear_join_enables();
    pg_plan_fuzz_clear_scan_enables();
}

static const char* pg_plan_fuzz_node_type_to_str(int type)
{
    switch (type) {
        case T_SeqScan:         return "SeqScan";
        case T_IndexScan:       return "IndexScan";
        case T_IndexOnlyScan:   return "IndexOnlyScan";
        case T_BitmapHeapScan:  return "BitmapHeapScan";
        case T_BitmapIndexScan: return "BitmapIndexScan";
        case T_HashJoin:        return "HashJoin";
        case T_NestLoop:        return "NestLoop";
        case T_MergeJoin:       return "MergeJoin";
        case T_Sort:            return "Sort";
        case T_Agg:             return "Agg";
        case T_Result:          return "Result";
        case T_Limit:           return "Limit";
        case T_SubqueryScan:    return "SubqueryScan";
        default:                return "Other Node";
    }
}

// This is function for changing current GUC's state
// This realization i get from `pg_hint_plan` extension
// I will use it for enabling hooks in postgresql

static int pg_plan_fuzz_set_config_option (
            const char* name,
            const char* value
            )
{
    int             result;
    MemoryContext   ccxt;
    GucContext      state;

    result  = 0;
    ccxt    = CurrentMemoryContext;
    state   = superuser() ? PGC_SUSET : PGC_USERSET;

    PG_TRY();
    {
        result = set_config_option(
            name,
            value,
            state,
            PGC_S_SESSION,
            GUC_ACTION_SAVE,
            true,
            0,
            false
        );
    }
    PG_CATCH();
    {
        ErrorData *errdata;

        MemoryContextSwitchTo(ccxt);
        errdata = CopyErrorData();
        FlushErrorState();

        ereport(
            DEBUG1,
            (errcode(errdata->sqlerrcode),
             errmsg("%s", errdata->message),
             errdata->detail ? errdetail("%s", errdata->hint) : 0)
            );

        FreeErrorData(errdata);
    }
    PG_END_TRY();

    return result;
}

// -----------------------------------------------------------------------------
//                            HOOKS - STATIC DECLARATIONS
// -----------------------------------------------------------------------------

static RelOptInfo *pg_plan_fuzz_join_search (
    PlannerInfo *root,
    int         levels_needed,
    List        *initial_rels
);

static void pg_plan_fuzz_post_parse_anlayze (
    ParseState  *pstate,
    Query       *query,
    JumbleState *jstate
);

static PlannedStmt *pg_plan_fuzz_planner (
    Query           *parse,
    const char      *query_string,
    int             cursorOptions,
    ParamListInfo   boundParams
);

static void pg_plan_fuzz_set_rel_pathlist (
    PlannerInfo     *root,
    RelOptInfo      *rel,
    Index           rti,
    RangeTblEntry   *rte
);

static void pg_plan_fuzz_relation_info_hook (
    PlannerInfo     *root,
    Oid             relationObjectid,
    bool            inhparent,
    RelOptInfo      *rel
);

static void pg_plan_fuzz_ExecutorEnd (
    QueryDesc *queryDesc
);

// -----------------------------------------------------------------------------
//                              HOOKS - IMPLEMENTATIONS
// -----------------------------------------------------------------------------

static RelOptInfo *pg_plan_fuzz_join_search (
    PlannerInfo     *root,
    int             levels_needed,
    List            *initial_rels
)
{
    RelOptInfo  *rel;

    if (prev_join_search)   rel = prev_join_search(
        root,
        levels_needed,
        initial_rels
    );

    else                    rel = standard_join_search(
        root,
        levels_needed,
        initial_rels
    );

    return rel;
}

static void pg_plan_fuzz_post_parse_anlayze (
    ParseState  *pstate,
    Query       *query,
    JumbleState *jstate
)
{
    current_enable_hashjoin         = enable_hashjoin;
    current_enable_mergejoin        = enable_mergejoin;
    current_enable_nestloop         = enable_nestloop;

    current_enable_seqscan          = enable_seqscan;
    current_enable_indexscan        = enable_indexscan;
    current_enable_indexonlyscan    = enable_indexonlyscan;

    if (prev_post_parse_analyzer_hook)  prev_post_parse_analyzer_hook(
        pstate,
        query,
        jstate
    );
}

static PlannedStmt *pg_plan_fuzz_planner (
    Query           *parse,
    const char      *query_string,
    int             cursorOptions,
    ParamListInfo   boundParams
)
{
    PlannedStmt *result;

    *is_select = true;

    if (parse->commandType != CMD_SELECT) *is_select = false;

    pg_plan_fuzz_index_system_analyzer(parse);

    if (logging_mode)
    {
        elog (INFO, "-----------------------------------------------------------------------------");
        elog (INFO, "                         LOGGING INFORMATION START");
        elog (INFO, "-----------------------------------------------------------------------------");
    }

    if (prev_planner)   result = prev_planner(
        parse,
        query_string,
        cursorOptions,
        boundParams
    );

    else                result = standard_planner(
        parse,
        query_string,
        cursorOptions,
        boundParams
    );

    if (logging_mode)
    {
        elog (INFO, "-----------------------------------------------------------------------------");
        elog (INFO, "                         LOGGING INFORMATION END");
        elog (INFO, "-----------------------------------------------------------------------------");
    }

    pg_plan_fuzz_clear();
    return result;
}

static void pg_plan_fuzz_set_rel_pathlist (
    PlannerInfo     *root,
    RelOptInfo      *rel,
    Index           rti,
    RangeTblEntry   *rte
)
{
    bool is_vector_active;
    int current_type;

    is_vector_active = pg_plan_fuzz_is_vector_active();

    if (!*is_select) return;
    *join_link = IsCatalogRelationOid(rte->relid);
    if (IsCatalogRelationOid(rte->relid)) return;

    if (prev_set_rel_pathlist)  prev_set_rel_pathlist(
        root,
        rel,
        rti,
        rte
    );

    // For now just place it there

    pg_plan_fuzz_scan_dump_choices(rel, rte);

    if (scan_recourse_level_ == scan_recourse_level && !is_vector_active)
        pg_plan_fuzz_scan_operator(0);

    if (is_vector_active)
    {
        // Here we are will get a slice from vector and use it
        // If slice length is less then 4, it means, that there is
        // not match data in vector for current plan mutations
        // Wrap it to ther procedure asap

        char* slice     = NULL;
        int dec         = 0;
        slice           = pg_plan_fuzz_slice(point_pos - 1);

        if (strlen(slice) < 4)
	    {
            // We need to clear all vals here, because ereport fully stops
            // program exectuion, so we can not clear it in planner - pg_plan_fuz

            int buffer = point_pos;

            pg_plan_fuzz_clear();
            ereport(ERROR,
            errmsg("Runtime error: Vector exhausted at point %d ( vector has %d values)"
                , buffer, (int)(strlen(vector) / 4)));
        }

        dec             = pg_plan_fuzz_hex_to_dec_string(slice);
        current_type    = pg_plan_fuzz_get_scan_type_by_val(dec);

        if (current_type != 0) pg_plan_fuzz_scan_operator(current_type);
    }

    if (logging_mode)
    {
        elog (INFO, "Enable SeqScan:\t\t\t%s",
        enable_seqscan ? "On" : "Off");
        elog (INFO, "Enable IndexScan:\t\t%s",
        enable_indexscan ? "On" : "Off");
        elog (INFO, "Enable IndexOnlyScan:\t\t%s",
        enable_indexonlyscan ? "On" : "Off");
        elog (INFO, "Enable BitmapScan:\t\t%s",
        enable_bitmapscan ? "On" : "Off");
        elog (INFO, "\n");
    }

    if (is_vector_active || scan_recourse_level != 0)
    {
        list_free_deep(rel->pathlist);
        rel->pathlist = NIL;
        list_free_deep(rel->partial_pathlist);
        rel->partial_pathlist = NIL;

        set_plain_rel_pathlist(root, rel, rte);
    }

    current_scan_pathlist = rel->pathlist;

    if (logging_mode)
    {
        ListCell *lc;
        Path     *path;

        foreach (lc, current_scan_pathlist)
        {
           path = (Path*)lfirst(lc);
           elog(INFO, "Scan Path Type:\t\t\t%s",
                   pg_plan_fuzz_node_type_to_str(path->pathtype));
        }
        elog(INFO, "\n");
    }

    if (scan_recourse_level_ == scan_recourse_level && !is_vector_active)
        pg_plan_fuzz_scan_coster(0);

    if (is_vector_active && current_type != 0)
	{

        bool is_type_exists = false;
        ListCell* lc;
        Path *existing_path;

        foreach (lc, rel->pathlist)
        {
            existing_path = (Path*)lfirst(lc);
            if (existing_path->pathtype == current_type)
            {
                is_type_exists = true;
                break;
            }
        }

        if (is_type_exists) pg_plan_fuzz_scan_coster(current_type);
        else elog(WARNING, "Tried to transform path that does not appeard");
    }
    scan_recourse_level_++;
    point_pos++;
    pg_plan_fuzz_clear_scan_enables();
}

static void pg_plan_fuzz_relation_info_hook (
    PlannerInfo     *root,
    Oid             relationObjectId,
    bool            inhparent,
    RelOptInfo      *rel
)
{

    if (prev_get_relation_info_hook)    prev_get_relation_info_hook(
        root,
        relationObjectId,
        inhparent,
        rel
    );
}

static void pg_plan_fuzz_ExecutorEnd (
    QueryDesc *queryDesc
)
{
    if (prev_ExecutorEnd)   prev_ExecutorEnd(queryDesc);
    else                    standard_ExecutorEnd(queryDesc);
    pg_plan_fuzz_clear();
}

static void
add_paths_to_joinrel_wrapper(PlannerInfo *root,
							 RelOptInfo *joinrel,
							 RelOptInfo *outerrel,
							 RelOptInfo *innerrel,
							 JoinType jointype,
							 SpecialJoinInfo *sjinfo,
							 List *restrictlist)
{
	int				save_nestlevel;
    bool            is_vector_active;

    // Here we save current nest level
    // And accept current vector state

    save_nestlevel = NewGUCNestLevel();
    is_vector_active = pg_plan_fuzz_is_vector_active();

    // Setup join_recourse_level_ variable if it's zero

    if (join_recourse_level_ == 0) join_recourse_level_ = 1;

    // Start transformation, if relations is not system


    current_join_pathlist = joinrel->pathlist;
    if (!is_vector_active)
    {
        pg_plan_fuzz_join_set_relids(
            outerrel->relids,
            innerrel->relids
        );

        pg_plan_fuzz_join_transformator();
    }

    // Call add_paths_to_joinrel from PG17, to add paths
    // that whas produced with GUC's turned on

    add_paths_to_joinrel(
        root,
        joinrel,
        outerrel,
        innerrel,
        jointype,
        sjinfo,
        restrictlist
    );

    // Then, we do costing. Cost of nodes that  we want to see in our plan
    // will be the cheapest


    if (!is_vector_active) pg_plan_fuzz_join_coster(0);

    if (logging_mode)
    {
        ListCell *lc;
        Path     *path;

        foreach (lc, joinrel->pathlist)
        {
            path = (Path*)lfirst(lc);
            elog (
                INFO,
                "Path type:\t\t\t%s",
                pg_plan_fuzz_node_type_to_str(path->pathtype)
            );
        }
    }


    AtEOXact_GUC(false, save_nestlevel);
}

static bool  pg_plan_fuzz_vector_string_check_hook (
        char **newval,
        void **extra,
        GucSource source
        )
{
    pg_plan_fuzz_vec_exception_handler(*newval);
    return true;
}

void _PG_init (void)
{
    if (logging_mode)
    {
        elog (INFO, "-----------------------------------------------------------------------------");
        elog (INFO, "                         PG_PLAN_FUZZ EXTENSION INIT");
        elog (INFO, "-----------------------------------------------------------------------------");
    }

    pg_plan_fuzz_init();

    MarkGUCPrefixReserved("pg_plan_fuzz");

    DefineCustomBoolVariable(
        "pg_plan_fuzz.dump_choices",
        "Turn on | off dumping",
        NULL,
        &dump_choices,
        false,
        PGC_USERSET,
        0,
        NULL,
        NULL,
        NULL
    );

    DefineCustomBoolVariable(
        "pg_plan_fuzz.logging_mode",
        "Turn on | off logs",
        NULL,
        &logging_mode,
        false,
        PGC_USERSET,
        0,
        NULL,
        NULL,
        NULL
    );

    DefineCustomBoolVariable(
        "pg_plan_fuzz.force_hashjoin",
        "Force planner/optimizer to use HashJoin in plan",
        NULL,
        &force_hashjoin,
        false,
        PGC_USERSET,
        0,
        NULL,
        NULL,
        NULL
    );

    DefineCustomBoolVariable(
        "pg_plan_fuzz.force_mergejoin",
        "Force planner/optimizer to use MergeJoin in plan",
        NULL,
        &force_mergejoin,
        false,
        PGC_USERSET,
        0,
        NULL,
        NULL,
        NULL
    );

    DefineCustomBoolVariable(
        "pg_plan_fuzz.force_nestloop",
        "Force planner/optimizer to use NestedLoop in plan",
        NULL,
        &force_nestloop,
        false,
        PGC_USERSET,
        0,
        NULL,
        NULL,
        NULL
    );

    DefineCustomBoolVariable(
        "pg_plan_fuzz.force_seqscan",
        "Force planner/optimizer to use SeqScan in plan",
        NULL,
        &force_seqscan,
        false,
        PGC_USERSET,
        0,
        NULL,
        NULL,
        NULL
    );

    DefineCustomBoolVariable(
        "pg_plan_fuzz.force_indexscan",
        "Force planner/optimizer to use IndexScan in plan",
        NULL,
        &force_indexscan,
        false,
        PGC_USERSET,
        0,
        NULL,
        NULL,
        NULL
    );

    DefineCustomBoolVariable(
        "pg_plan_fuzz.force_indexonlyscan",
        "Force planner/optimizer to use IndexOnlyScan in plan",
        NULL,
        &force_indexonlyscan,
        false,
        PGC_USERSET,
        0,
        NULL,
        NULL,
        NULL
    );

        DefineCustomBoolVariable(
        "pg_plan_fuzz.force_bitmapscan",
        "Force planner/optimizer to use BitmapScan in plan",
        NULL,
        &force_bitmapscan,
        false,
        PGC_USERSET,
        0,
        NULL,
        NULL,
        NULL
    );

    DefineCustomIntVariable(
        "pg_plan_fuzz.join_recourse_level",
        "Current query join_recourse_level",
        NULL,
        &join_recourse_level,
        0,
        0,
        MAX_JOIN_RECOURSE_LEVEL,
        PGC_USERSET,
        0,
        NULL,
        NULL,
        NULL
    );

    DefineCustomIntVariable(
        "pg_plan_fuzz.scan_recourse_level",
        "Current query scan_recourse_level",
        NULL,
        &scan_recourse_level,
        0,
        0,
        MAX_JOIN_RECOURSE_LEVEL,
        PGC_USERSET,
        0,
        NULL,
        NULL,
        NULL
    );

    DefineCustomStringVariable(
        "pg_plan_fuzz.vector",
        "pg_plan_fuzz vector",
        "Vector for plan manipulations",
        &vector,
        "000000000000",
        PGC_USERSET,
        0,
        pg_plan_fuzz_vector_string_check_hook,
        NULL,
        NULL
    );

    prev_join_search                        = join_search_hook;
    join_search_hook                        = pg_plan_fuzz_join_search;
    prev_post_parse_analyzer_hook           = post_parse_analyze_hook;
    post_parse_analyze_hook                 = pg_plan_fuzz_post_parse_anlayze;
    prev_planner                            = planner_hook;
    planner_hook                            = pg_plan_fuzz_planner;
    prev_set_rel_pathlist                   = set_rel_pathlist_hook;
    set_rel_pathlist_hook                   = pg_plan_fuzz_set_rel_pathlist;
    prev_get_relation_info_hook             = get_relation_info_hook;
    get_relation_info_hook                  = pg_plan_fuzz_relation_info_hook;
    prev_ExecutorEnd                        = ExecutorEnd_hook;
    ExecutorEnd_hook                        = pg_plan_fuzz_ExecutorEnd;
}

#define make_join_rel pg_plan_fuzz_make_join_rel
#define add_paths_to_joinrel add_paths_to_joinrel_wrapper
#include "core.c"
#include "make_join_rel.c"
#undef make_join_rel
#undef add_paths_to_joinrel
