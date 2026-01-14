//#####################################
//# Adaptive Noise Cancellation(ANC)  #
//# Sogang Univ. IIP Lab              #
//#####################################

#include <windows.h>

//#####################
//#  전역 변수 선언   #
//#####################
// 윈도우 관련
LRESULT CALLBACK WndProc(HWND,UINT,WPARAM,LPARAM);
HWND hOpenWav, hWavPath, hStartANC;
HINSTANCE g_hInst;
LPSTR lpszClass="Adaptive Noise Cancellation(ANC) - IIP Lab";

// 함수 prototype 선언
void SignalProcessing(char *inFileName);


int APIENTRY WinMain(HINSTANCE hInstance,HINSTANCE hPrevInstance,LPSTR lpszCmdParam,int nCmdShow)
{
	HWND hWnd;
	MSG Message;
	WNDCLASS WndClass;
	g_hInst=hInstance;
		
	WndClass.cbClsExtra=0;											// windows 가 내부적으로 사용하는 예약영역, 사용 안할시 0
	WndClass.cbWndExtra=0;											// 위와 동일
	WndClass.hbrBackground=(HBRUSH)GetStockObject(WHITE_BRUSH);     // window 배경 색상
	WndClass.hCursor=LoadCursor(NULL,IDC_ARROW);					// window가 사용할 마우스 커서
	WndClass.hIcon=LoadIcon(NULL,IDI_APPLICATION);					// window가 사용할 최소화되었을 경우 출력될 아이콘
	WndClass.hInstance=hInstance;									// window 클래스를 사용하는 프로그램의 번호
	WndClass.lpfnWndProc=(WNDPROC)WndProc;							// window 메세지 처리 함수 지정, 메세지 발생할때마다 처리하는 함수 이름
	WndClass.lpszClassName=lpszClass;								// window class 이름 정의
	WndClass.lpszMenuName=NULL;										// window가 사용할 메뉴 지정, 메뉴 사용 안할시 NULL
	WndClass.style=CS_HREDRAW | CS_VREDRAW;							// window style 지정(수직,수평크기 변할때 윈도우 다시그림)
	RegisterClass(&WndClass);

	// window 생성	
	hWnd=CreateWindow(lpszClass,lpszClass,WS_OVERLAPPEDWINDOW,CW_USEDEFAULT,CW_USEDEFAULT,380,120,NULL,(HMENU)NULL,hInstance,NULL);
	
	// window 출력
	ShowWindow(hWnd,nCmdShow);	

	while(GetMessage(&Message,0,0,0)) {  
		TranslateMessage(&Message);
		DispatchMessage(&Message);
	}
	return Message.wParam;
}     


LRESULT CALLBACK WndProc(HWND hWnd,UINT iMessage,WPARAM wParam,LPARAM lParam)
{
	OPENFILENAME OFN;
	static char lpstrFile[MAX_PATH]="", lpstrFileTitle[MAX_PATH]="";

	switch(iMessage) {

		case WM_CREATE:			
			hOpenWav = CreateWindow("button","WAV 입력",WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 170,30,80,25,hWnd,(HMENU)1,g_hInst,NULL); 
			hStartANC = CreateWindow("button","ANC 시작",WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 260,30,80,25,hWnd,(HMENU)2,g_hInst,NULL); 
			hWavPath = CreateWindow("edit",NULL,WS_CHILD | WS_VISIBLE | WS_BORDER | ES_AUTOHSCROLL,20,30,150,25,hWnd,(HMENU)3,g_hInst,NULL);			
			return 0;		

		case WM_COMMAND:
			// control의 ID 받아 처리
			switch(LOWORD(wParam))
			{				
				// WAV open
				case 1:
					memset(&OFN, 0, sizeof(OPENFILENAME));
					OFN.lStructSize = sizeof(OPENFILENAME);
					OFN.hwndOwner=hWnd;
					OFN.lpstrFilter="WAV file(*.wav)\0*.wav\0"; //"전체
					OFN.lpstrFile=lpstrFile;
					OFN.lpstrFileTitle=lpstrFileTitle;
					OFN.nMaxFile=MAX_PATH;
					OFN.nMaxFileTitle=MAX_PATH;
					if (GetOpenFileName(&OFN)!=0)
						SetWindowText(hWavPath, lpstrFileTitle);
					break;

				// Start ANC
				case 2:
					SignalProcessing(lpstrFile);
					MessageBox(hWnd, "ANC가 수행되었습니다.\r\n result.wav로 저장됩니다.","ANC 수행 완료",MB_OK);
					break;
			}
			return 0;

		case WM_DESTROY:
			PostQuitMessage(0);
			return 0;
	}

	return(DefWindowProc(hWnd,iMessage,wParam,lParam));
}
