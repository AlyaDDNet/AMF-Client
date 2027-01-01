from pathlib import Path
import tempfile
import unittest

from apply_product_mutation import MutationError, apply


class ProductMutationPatchTest(unittest.TestCase):
	def test_drop_hook_targets_only_hook_press_handler(self):
		with tempfile.TemporaryDirectory() as directory:
			source = Path(directory)
			path = source / "src/game/client/components/controls.cpp"
			path.parent.mkdir(parents=True)
			path.write_text(
				"\tint *pVariable = pState->m_apVariables[g_Config.m_ClDummy];\n"
				"\tconst int Stroke = pResult->GetInteger(0);\n",
				encoding="utf-8",
			)
			self.assertEqual(apply(source, "drop-hook-press"), path)
			self.assertIn("pState->m_Input == INPUT_HOOK", path.read_text(encoding="utf-8"))

	def test_drop_metadata_targets_only_first_identity_send_loop(self):
		with tempfile.TemporaryDirectory() as directory:
			source = Path(directory)
			path = source / "src/engine/client/client.cpp"
			path.parent.mkdir(parents=True)
			path.write_text(
				"\tfor(const auto &InfoMessage : aInfoMessages)\n\t{\n\t\tCMsgPacker Msg(InfoMessage.m_MsgId, true);\n",
				encoding="utf-8",
			)
			self.assertEqual(apply(source, "drop-amf-identity"), path)
			self.assertIn("NETMSG_IAMBESTCLIENT", path.read_text(encoding="utf-8"))

	def test_drop_input_targets_send_message_only(self):
		with tempfile.TemporaryDirectory() as directory:
			source = Path(directory)
			path = source / "src/engine/client/client.cpp"
			path.parent.mkdir(parents=True)
			path.write_text(
				"int CClient::SendMsg(int Conn, CMsgPacker *pMsg, int Flags)\n{\n"
				"\tif(State() == IClient::STATE_OFFLINE)\n\t\treturn 0;\n}\n",
				encoding="utf-8",
			)
			self.assertEqual(apply(source, "drop-input-packets"), path)
			self.assertIn("pMsg->m_MsgId == NETMSG_INPUT", path.read_text(encoding="utf-8"))

	def test_unknown_mutation_is_rejected(self):
		with tempfile.TemporaryDirectory() as directory:
			with self.assertRaises(MutationError):
				apply(Path(directory), "unknown")


if __name__ == "__main__":
	unittest.main()
