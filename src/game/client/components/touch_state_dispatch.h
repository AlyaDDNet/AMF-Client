#ifndef GAME_CLIENT_COMPONENTS_TOUCH_STATE_DISPATCH_H
#define GAME_CLIENT_COMPONENTS_TOUCH_STATE_DISPATCH_H

class CTouchStateDispatch
{
	bool m_WasActive = false;

public:
	bool ShouldDispatch(bool HasActiveFingers)
	{
		const bool Dispatch = HasActiveFingers || m_WasActive;
		m_WasActive = HasActiveFingers;
		return Dispatch;
	}
};

#endif // GAME_CLIENT_COMPONENTS_TOUCH_STATE_DISPATCH_H
