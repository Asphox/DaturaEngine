#ifndef DTR_ERROR_H
#define DTR_ERROR_H

#ifdef __cplusplus
extern "C" {
#endif

typedef enum DTR_Error
{
	DTR_ESuccess,				// The operation completed successfully.
	DTR_EFailure,				// A general failure occurred.
	DTR_EAlreadyExists,			// The item being added already exists.
	DTR_EUnknown,				// An unknown error occurred.
	DTR_EInvalidParameter,		// An invalid parameter was passed to a function.
	DTR_EOutOfSpace,			// There is not enough space to complete the operation.
}DTR_Error;

#ifdef __cplusplus
}
#endif

#endif // DTR_ERROR_H
