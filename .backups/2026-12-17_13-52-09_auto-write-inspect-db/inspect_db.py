import sqlite3, json, os
p = r'C:\Users\vania\.review-hub\hub.db'
c = sqlite3.connect(p)
print('TABLES')
for name, sql in c.execute("select name, sql from sqlite_master where type='table'"):
    print(name, sql[:500])
print('WORKSPACES')
for row in c.execute("select * from workspaces"):
    print(row[:3], len(row))
