10 open15,11,15
15 print#15,"cd:t.d64":input#15,a,b$,c,d:print"cd";a;b$
20 open2,11,2,"#"
25 gosub100
30 print#15,"u1 2 0 18 0":print"u1 dr0";:gosub100
40 print#15,"u1 2 1 18 0":print"u1 dr1";:gosub100
50 print#15,"b-a 1 1 1":print"b-a dr1";:gosub100
60 print#15,"b-a 0 1 2":print"b-a dr0";:gosub100
70 close2:close15:print"ende":end
100 input#15,a,b$,c,d:printa;b$;c;d:return
