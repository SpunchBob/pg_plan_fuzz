# Postgres Plan Fuzzing Extension 

`pg_plan_fuzz` - is a Plan Fuzzing extension for **PostgreSQL 17**, which gives you ablitiy to generate different plans.
Postgres Plan Fuzzing Extension uses optimizer hook and wrapers of PostgreSQL 17 planner pipeline functions to change 
nodes of plan, that will be generating, by applying GUC's and costs rules for scan and join relations in query. It using 
a vector of bwords to specificate plan transformations. You can use it mechanicaly by changing vector, but u personally 
recomend you to use fuzzin-program for better experience.

## Ranges

Here you can see rules ranges, that choose which will chose to which node type we change:

Scan Transformations:



## Ranges

Here you can see rules ranges, that choose which will chose to which node type we change:

Scan Transformations:

1. SeqScan 		( from 0 to 16838 )
2. IndexScan 		( from 16484 to 32766 )
3. IndexOnlyscan 	( from 32766 to 49149 )
4. BitmapScan 		( from 49149 to 65536 )

Join Transfromations:

1. HashJoin 		( from 0 to 21845 )
2. MergeJoin 		( from 21845 to 43690 )
3. NestLoop 		( from 43690 to 65436 )
