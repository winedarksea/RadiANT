import sys,glob,re,collections
def load(d):
    su={};edges=collections.defaultdict(set)
    for f in glob.glob(d+"/**/*.ci",recursive=True):
        for l in open(f,errors="replace"):
            m=re.match(r'node: \{ title: "([^"]+)" label: "([^"]*)"',l)
            if m:
                k=re.search(r'(\d+) bytes \((\w+)',m[2])
                if k: su[m[1]]=int(k[1])
            m=re.match(r'edge: \{ sourcename: "([^"]+)" targetname: "([^"]+)"',l)
            if m: edges[m[1]].add(m[2])
    return su,edges
su,e=load(sys.argv[1])
memo={}
def deep(f,seen=()):
    if f in memo: return memo[f]
    if f in seen: return (0,[f+"!REC"])
    b=(0,[])
    for t in e.get(f,()):
        x=deep(t,seen+(f,)); b=max(b,x,key=lambda z:z[0])
    r=(su.get(f,0)+b[0],[f.split("/")[-1].split(":")[-1]+"=%s"%su.get(f,"?")]+b[1]); memo[f]=r; return r
for pat in sys.argv[2:]:
    for f in sorted(set(su)|set(e)):
        if re.search("(^|:)"+pat+"$",f): d=deep(f); print(d[0]," > ".join(d[1]))
