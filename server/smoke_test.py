import socket, threading, time, queue, sys
PORT=int(sys.argv[1])
class C:
    def __init__(s, cid):
        s.cid=cid; s.sock=socket.create_connection(("127.0.0.1",PORT)); s.rid=0
        s.res=queue.Queue(); s.evts=[]; s.buf=b""
        threading.Thread(target=s.reader,daemon=True).start()
    def reader(s):
        while True:
            d=s.sock.recv(1024)
            if not d: s.res.put("EOF"); return
            s.buf+=d
            while b"\n" in s.buf:
                l,s.buf=s.buf.split(b"\n",1); l=l.decode()
                if l.startswith("EVT"): s.evts.append(l)
                else: s.res.put(l)
    def raw(s, line):
        s.sock.sendall((line+"\n").encode()); return s.res.get(timeout=12)
    def req(s, *a):
        s.rid+=1; return s.raw(";".join(["REQ",str(s.rid),s.cid]+list(a)))
    def wait_evt(s, sub, t=15):
        end=time.time()+t
        while time.time()<end:
            if any(sub in e for e in s.evts): return True
            time.sleep(0.02)
        return False
def check(name, got, exp):
    ok = got==exp if not callable(exp) else exp(got)
    print(("PASS " if ok else "FAIL ")+name+" -> "+str(got)); 
    if not ok: check.fail+=1
check.fail=0
A,B,C2=C("A"),C("B"),C("C")
check("HELLO A", A.req("HELLO"), lambda r:r.startswith("RES;1;OK;") and r.endswith(";IDLE;0"))
B.req("HELLO"); C2.req("HELLO")
dup=C("A"); check("dup HELLO A", dup.req("HELLO"), "RES;1;ERR;DUPLICATE")
check("before HELLO", C("B").raw("REQ;1;B;LIST"), "RES;1;ERR;BAD_STATE")
check("START by B", B.req("START","5000","5000"), "RES;2;ERR;CONFLICT")
check("START bad", A.req("START","100","5000"), "RES;2;ERR;BAD_REQUEST")
check("VOTE in IDLE", C2.req("VOTE","I1"), "RES;2;ERR;BAD_STATE")
check("START", A.req("START","5000","5000"), "RES;3;OK")
check("PHASE IDEAS evt to C", C2.wait_evt("EVT;PHASE;IDEAS;5000"), True)
check("ADD I1", A.req("ADD","I1","Темна тема"), "RES;4;OK")
B.req("ADD","I2","Друга"); B.req("ADD","I3","Третя"); check("ADD I4", C2.req("ADD","I4","Четверта"), lambda x:x.endswith(";OK"))
check("ADD dup", C2.req("ADD","I1","x"), lambda x:x.endswith("ERR;DUPLICATE"))
check("ADD bad id", C2.req("ADD","I0","x"), lambda x:x.endswith("ERR;BAD_REQUEST"))
check("ADD long", C2.req("ADD","I9","я"*81), lambda x:x.endswith("ERR;BAD_REQUEST"))
check("UNKNOWN", C2.req("FOO"), lambda x:x.endswith("ERR;UNKNOWN_OP"))
check("IDEA evt to B", B.wait_evt("EVT;IDEA;I1;A;Темна тема"), True)
check("A no own IDEA evt", not any("IDEA;I1" in e for e in A.evts), True)
check("LIST", C2.req("LIST"), lambda r: ";OK;IDEAS;" in r and r.endswith(";I1|A|Темна тема,I2|B|Друга,I3|B|Третя,I4|C|Четверта"))
check("VOTE too early", A.req("VOTE","I1"), "RES;5;ERR;BAD_STATE")
check("wait VOTING", A.wait_evt("EVT;PHASE;VOTING"), True)
check("ADD in VOTING", A.req("ADD","I5","late"), "RES;6;ERR;BAD_STATE")
# concurrent votes
r={}
def v(c,i,k): r[k]=c.req("VOTE",i)
ts=[threading.Thread(target=v,args=(A,"I1","a1")),threading.Thread(target=v,args=(B,"I2","b1")),threading.Thread(target=v,args=(C2,"I3","c1"))]
[t.start() for t in ts]; [t.join() for t in ts]
A.req("VOTE","I3"); B.req("VOTE","I3"); B.req("VOTE","I4"); C2.req("VOTE","I4")
check("C dup I3", C2.req("VOTE","I3"), lambda x:x.endswith("ERR;DUPLICATE"))
check("B 4th vote", B.req("VOTE","I1"), lambda x:x.endswith("ERR;CONFLICT"))
check("vote missing", A.req("VOTE","I7"), lambda x:x.endswith("ERR;NOT_FOUND"))
check("RESULTS early", A.req("RESULTS"), lambda x:x.endswith("ERR;BAD_STATE"))
# T5: B disconnects without QUIT, reconnects, limit persists
B.sock.shutdown(socket.SHUT_RDWR); time.sleep(0.3)
B2=C("B"); check("B reconnect", B2.req("HELLO"), lambda x:x.startswith("RES;1;OK;"))
check("B still at 3", B2.req("VOTE","I1"), lambda x:x.endswith("ERR;CONFLICT"))
check("wait CLOSED", A.wait_evt("EVT;PHASE;CLOSED;0"), True)
check("RESULT_READY", C2.wait_evt("EVT;RESULT_READY"), True)
check("RESULTS", A.req("RESULTS"), lambda x:x.endswith("OK;I3=3,I4=2,I1=1,I2=1;I3,I4,I1"))
check("VOTE after CLOSED", C2.req("VOTE","I1"), lambda x:x.endswith("ERR;BAD_STATE"))
check("PROBE", C2.req("PROBE","tok42"), lambda x:x.endswith("OK;tok42"))
check("QUIT", A.req("QUIT"), lambda x:x.endswith(";OK"))
check("closed after QUIT", A.res.get(timeout=2), "EOF")
print("FAILS:", check.fail)
