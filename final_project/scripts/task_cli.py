"""Read or change the Pi's persistent task memory over paired HTTPS."""
import argparse
import ipaddress
import json
from pathlib import Path
import ssl
from urllib.error import HTTPError, URLError
from urllib.request import Request,urlopen

ROOT=Path(__file__).resolve().parents[1]

if __name__=='__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--host',default='172.28.103.33')
    sub=parser.add_subparsers(dest='command',required=True)
    sub.add_parser('list').add_argument('--all',action='store_true')
    for action in ('remember','complete','forget'):
        sub.add_parser(action).add_argument('task',nargs='+')
    args=parser.parse_args()
    try:
        host=ipaddress.IPv4Address(args.host)
        token=(ROOT/'.device-token').read_text().strip()
        if not 24<=len(token)<=128 or any(not(c.isascii() and (c.isalnum() or c in '_-')) for c in token):
            raise ValueError('Invalid local pairing token')
        context=ssl.create_default_context(cafile=str(ROOT/'.tls/server.crt'))
        path='?include_completed=true' if args.command=='list' and args.all else ''
        data=None
        if args.command!='list':
            path='/'+args.command
            data=json.dumps({'task':' '.join(args.task)}).encode()
        request=Request(f'https://{host}:8443/tasks{path}',data=data,headers={
            'Authorization':f'Bearer {token}','Content-Type':'application/json'})
        with urlopen(request,context=context,timeout=10) as response:
            result=json.loads(response.read(131072))
        print(json.dumps(result,indent=2))
        raise SystemExit(0 if result.get('ok') else 1)
    except HTTPError as exc:
        raise SystemExit(f'Pi returned HTTP {exc.code}; check arguments and backend version')
    except (OSError,ValueError,URLError) as exc:
        raise SystemExit(f'Task request failed ({type(exc).__name__}); check Pi connection and pairing')
