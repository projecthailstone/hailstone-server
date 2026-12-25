"""Render private-environment templates using only synthetic input. Starts no services."""
import json
import os
from pathlib import Path
import subprocess
import unittest

ROOT = Path(__file__).resolve().parents[1]


def render(template, legacy=False):
    env = dict(PATH=os.environ['PATH'], SERVER_ADDRESS='192.0.2.1', HTS_DIR='/tmp/fixture')
    for field in ('DB_NAME', 'DB_USER', 'DB_PASSWORD', 'DB_ROOT_PASSWORD', 'WORLD_KEY',
                  'SERVER_LONGNAME', 'SERVER_SHORTNAME', 'TEST_ACCOUNT', 'TEST_PASSWORD'):
        env[field] = 'fixture'
    env['MIN_ZONE_PROCESSES'] = '2'
    if legacy:
        env.update(SPIRE_ADMIN_USER='fixture', SPIRE_ADMIN_PASSWORD='fixture')
    return json.loads(subprocess.check_output([
        'docker', 'compose', '--env-file', '/dev/null', '-f', template,
        'config', '--format', 'json',
    ], env=env, cwd=ROOT))


class ControlCompose(unittest.TestCase):
    def test_fresh_stack(self):
        fresh = render('docker-compose.control.yml')
        legacy = render('docker-compose.yml', legacy=True)
        self.assertNotEqual(fresh['name'], legacy['name'])
        self.assertEqual(set(fresh['services']), {'db', 'server'})
        for name in fresh['services']:
            self.assertNotEqual(fresh['services'][name]['container_name'],
                                legacy['services'][name]['container_name'])
        self.assertNotEqual(fresh['volumes']['hst-db-data']['name'],
                            legacy['volumes']['hst-db-data']['name'])
        server = fresh['services']['server']
        self.assertEqual(server['environment']['HST_CONTROL_ONLY'], '1')
        self.assertFalse(any(key.startswith('SPIRE') for key in server['environment']))
        self.assertTrue(all('spire' not in v['target'] for v in server['volumes']))
        self.assertEqual(next(v['source'] for v in server['volumes'] if v['target'] == '/server'),
                         str(ROOT / 'control-runtime'))
        self.assertEqual(server['ports'], [p for p in legacy['services']['server']['ports'] if p['target'] != 3000])
        self.assertTrue(any(p['target'] == 3010 and p['host_ip'] == '127.0.0.1' for p in server['ports']))
        self.assertIn('test -f .hst-control-only', server['command'][-1])
        subprocess.run(['bash', '-n', '-c', server['command'][-1]], check=True)


if __name__ == '__main__':
    unittest.main()
