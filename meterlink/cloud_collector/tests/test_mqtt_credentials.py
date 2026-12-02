from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from collector import mqtt_credentials


class CredentialsTests(unittest.TestCase):
    def test_public_broker_compatibility_and_complete_private_credentials(self):
        self.assertEqual(mqtt_credentials(None, None), (None, None))
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory)/'password'
            path.write_text('example-test-secret\n')
            self.assertEqual(mqtt_credentials('collector', path), ('collector', 'example-test-secret'))

    def test_partial_authentication_fails_instead_of_silently_connecting_anonymously(self):
        with self.assertRaises(ValueError):
            mqtt_credentials('collector', None)
        with self.assertRaises(ValueError):
            mqtt_credentials(None, Path('unused'))

    def test_invalid_secret_is_rejected_without_echoing_its_contents(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory)/'password'
            for value in ('', '\n', 'private-first\nprivate-second', 'private\0content'):
                path.write_text(value)
                with self.assertRaises(ValueError) as error:
                    mqtt_credentials('collector', path)
                self.assertNotIn('private', str(error.exception))


if __name__ == '__main__':
    unittest.main()
