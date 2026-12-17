import bisect, collections, subprocess, sys
entries=[]
for line in subprocess.check_output(['nm','-n','-S','-C',sys.argv[1]],text=True).splitlines():
    parts=line.split(None,3)
    if len(parts)==4 and parts[2] in ('t','T','W','w'):
        entries.append((int(parts[0],16),int(parts[1],16),parts[3].split('(')[0]))
keys=[e[0] for e in entries]
for path in sys.argv[2:]:
    hist=collections.Counter()
    with open(path) as f:
        for line in f:
            address,name=line.split()
            address=int(address,16)
            start,size,func=entries[bisect.bisect_right(keys,address)-1]
            hist[func if start<=address<start+size else name]+=1
    print(path, hist.total())
    for name,count in hist.most_common():
        print(f'{count:5d} {100*count/hist.total():6.2f}% {name}')
