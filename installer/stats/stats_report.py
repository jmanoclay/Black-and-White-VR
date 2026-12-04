# Prints the launch counter's numbers (see worker.js), without the owner's own launches.
#   python -I stats_report.py [--all]
# Reads two private files outside the repo: %USERPROFILE%\.bwvr\stats_url.txt (the Worker's address,
# e.g. https://bwvr-stats.<name>.workers.dev) and %USERPROFILE%\.bwvr\stats_key.txt (its STATS_KEY).
# Left out (unless --all): this computer's launcher id (LaunchId in %LOCALAPPDATA%\BWVR\settings.json,
# read here, never stored in the repo) and the all-zeros id of the test pings.
import json, os, sys, urllib.request

home = os.path.join(os.path.expanduser('~'), '.bwvr')
url = open(os.path.join(home, 'stats_url.txt'), encoding='utf-8').read().strip().rstrip('/')
key = open(os.path.join(home, 'stats_key.txt'), encoding='utf-8').read().strip()

exclude = []
if '--all' not in sys.argv[1:]:
    exclude.append('0' * 32)
    try:
        with open(os.path.join(os.environ.get('LOCALAPPDATA', ''), 'BWVR', 'settings.json'), encoding='utf-8-sig') as f:
            mine = (json.load(f).get('LaunchId') or '').strip().lower()
        if mine: exclude.append(mine)
    except (OSError, ValueError): pass

headers = {'Authorization': 'Bearer ' + key, 'User-Agent': 'bwvr-stats'}
if exclude: headers['X-Exclude'] = ','.join(exclude)
with urllib.request.urlopen(urllib.request.Request(url + '/stats', headers=headers)) as r: s = json.load(r)

if exclude and 'excluded' not in s:
    print('(The Worker is older than this script and counts everyone: paste installer/stats/worker.js into it.)\n')
t = s['total']
print('All time: %s players, %s launches (since %s)' % (t['players'] or 0, t['launches'] or 0, t['since'] or '-'))
e = s.get('excluded')
if e and e.get('players'):
    print('Left out: %s launches by you and the test pings (last %s); --all counts them' % (e['launches'] or 0, e['last'] or '-'))
print('\nPlayers on each version, last 7 days:')
for v in s['versions_7d']: print('  %-8s %d' % (v['version'], v['players']))
fresh = {d['day']: d['new_players'] for d in s['new_players']}
print('\nLast 30 days:   players  new  launches')
for d in s['days']:
    print('  %s  %7d  %3d  %8d' % (d['day'], d['players'], fresh.get(d['day'], 0), d['launches']))
