drop table if exists t1;
drop table if exists t2;
drop table if exists t3;

create table t1 
(
    a INT,
    b TEXT
);

create table t2 
(
    c INT,
    d TEXT
);

create table t3 
(
    e INT,
    f TEXT
);

insert into t1
values 
( 1, '1' ),
( 2, '2' ),
( 3, '3' ),
( 4, '4' ),
( 5, '5' ),
( 6, '6' ),
( 7, '7' ),
( 8, '8' ),
( 9, '9' ),
( 10, '10' ),
( 11, '11' ),
( 12, '12' ),
( 13, '13' ),
( 14, '14' ),
( 15, '15' );

insert into t2
values
( 1, '1' ),
( 2, '2' ),
( 3, '3' ),
( 4, '4' ),
( 5, '5' ),
( 6, '6' ),
( 7, '7' ),
( 8, '8' ),
( 9, '9' ),
( 10, '10' ),
( 11, '11' ),
( 12, '12' ),
( 13, '13' ),
( 14, '14' ),
( 15, '15' );

insert into t3
values 
( 1, '1' ),
( 2, '2' ),
( 3, '3' ),
( 4, '4' ),
( 5, '5' ),
( 6, '6' ),
( 7, '7' ),
( 8, '8' ),
( 9, '9' ),
( 10, '10' ),
( 11, '11' ),
( 12, '12' ),
( 13, '13' ),
( 14, '14' ),
( 15, '15' );

create index t1_idx_a on t1 ( a ) ;
create index t1_idx_b on t1 ( b ) ;
create index t2_idx_c on t2 ( c ) ;
create index t2_idx_d on t2 ( d ) ;

/*
 Fixed Test

 Input nodes
 Scans:
 - SeqScan t1
 - SeqScan t2
 - SeqScan t3
 Joins:
 - HashJoin t1 | t2
 - HashJoin t2 | t3
 - HashJoin t1 | t3
 - HashJoin t1 | t2 | t3
*/

LOAD 'pg_plan_fuzz';

set pg_plan_fuzz.dump_choices = on;

explain select t1.a, t2.c from t1 join t2 on t1.a = t2.c join t3 on t2.c = t3.e;

/*
 Fixed Test

 Set vector : ( 0000 , 4064, 7FFE, 0000, 5555, FFFF, 5555 )

 Scans:
 - SeqScan 		t1
 - IndexScan 		t2
 - IndexOnlyScan 	t3
 Joins:
 - HashJoin 	t1 | t2
 - MergeJoin 	t2 | t3
 - NestLoop 	t1 | t3
 - MergeJoin 	t1 | t2 | t3
*/

set pg_plan_fuzz.vector = "000040647FFE00005555FFFF5555";

explain select t1.a, t2.c from t1 join t2 on t1.a = t2.c join t3 on t2.c = t3.e;

/*
 Force test

 Set vector to ( 0000 ) 	- diactivate vector

 Set force_indexscan = true 	- force some indexscan
 Set scan_recourse_level = 3   - force indexscan for t3
 Set force_mergejoin = true 	- force some mergejoin
 Set join_recourse_level = 2   - force mergejoin for t2 | t3
*/

set pg_plan_fuzz.vector = "0000";
explain select * from t1 join t2 on t1.a = t2.c join t3 on t2.c = t3.e;

/*
 Non-appeared variants
 
 Set vector to ( FFFF, FFFF, FFFF, 0000, 0000, 0000, 0000 )

 Scans:
 - Bitmap | t1
 - Bitmap | t2
 - Bitmap | t3
 
 But we will not get ant bitmap, because we do not have any WHERE condition
*/

set pg_plan_fuzz.vector =  "FFFFFFFFFFFF0000000000000000";
explain select * from t1 join t2 on t1.a = t2.c join t3 on t2.c = t3.e;  


 
