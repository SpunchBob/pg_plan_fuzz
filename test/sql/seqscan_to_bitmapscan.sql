drop table if exists t1;
drop table if exists t2;
drop table if exists t3;
drop table if exists t4;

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

create table t4
(
    g INT,
    h TEXT
);

create index t1_idx on t1 ( a );
create index t2_idx on t2 ( c );

LOAD 'pg_plan_fuzz';

set pg_plan_fuzz.force_bitmapscan = on;
set pg_plan_fuzz.scan_recourse_level = 2;

explain select * from t1 join t2 on t1.a = t2.c join t3 on t2.c = t3.e where t1.a = 4 or t1.a = 5;
select * from t1 join t2 on t1.a = t2.c join t3 on t2.c = t3.e where t1.a = 4 or t1.a = 5;
