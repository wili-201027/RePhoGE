var counter 0

node 1 Event OnStart
node 2 GetVar counter
node 3 Const 1
node 4 Add
node 5 SetVar counter

exec 1 0 5
data 2 4 0
data 3 4 1
data 4 5 0
