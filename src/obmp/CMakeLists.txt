# get current directory sources files
aux_source_directory(${CMAKE_CURRENT_SOURCE_DIR} obmp_srcs)

set(OBMP_SRCS
    ${obmp_srcs}
    PARENT_SCOPE
    )

set(OBMP_INCS
    ${CMAKE_CURRENT_SOURCE_DIR}
    PARENT_SCOPE
    )
