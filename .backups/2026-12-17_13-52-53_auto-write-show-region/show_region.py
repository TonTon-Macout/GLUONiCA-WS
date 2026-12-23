from pathlib import Path
old = Path(r'C:\Users\vania\AppData\Local\Temp\opencode\main_current.cpp').read_text(encoding='utf-8').splitlines(keepends=True)
cur = Path(r'C:\Users\vania\Documents\GitHub\GLUONiCA-WS\src\main.cpp').read_text(encoding='utf-8').splitlines(keepends=True)

def show(lines, start, end, title):
    print(f'--- {title} {start}-{end} ---')
    for i in range(start-1, min(end, len(lines))):
        print(f'{i+1:5d}: {lines[i].rstrip()[:180]}')

show(old, 1300, 1325, 'old start')
show(cur, 1300, 1330, 'cur start')
# find end marker
for i,l in enumerate(old,1):
    if '} wifi;' in l:
        print('old wifi end', i)
        show(old, i-15, i+15, 'old end')
        break
for i,l in enumerate(cur,1):
    if '} wifi;' in l:
        print('cur wifi end', i)
        show(cur, i-15, i+15, 'cur end')
        break
